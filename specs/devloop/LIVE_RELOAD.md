# Live Reload and Preview Runtime

Status: **Draft**. Tauri, Expo, Capacitor and Flutter already offer hot reload
and device development. Tureen's goal is not to be first; it is to make the
loop **uniform across desktop and mobile, cheaper per change, and observable
by agents**, measured by the extended benchmarks.

## Goal

Install a dev build once per device. After that, every frontend change appears
on every connected device without reinstalling, using the cheapest possible
update level, with clear feedback about what happened.

## Update levels

| Level | Name | Trigger examples | What happens | Native toolchain? |
|---|---|---|---|---|
| 1 | Hot update | CSS, TS/JS modules, components accepting HMR | Vite HMR / framework fast refresh; state preserved | No |
| 2 | Soft reload | HMR boundary not accepted, route files, HTML entry | WebView reload; native process and connections kept | No |
| 3 | Runtime restart | `tureen.json` windows, capabilities, CSP, module profile within the installed dev runtime | Dev runtime re-reads the manifest and recreates windows | No |
| 4 | Native rebuild | Native plugin sources, a module not in the installed profile | Rebuild plugin (cached by hash) and hot-swap if the platform allows, else restart | Yes, only for that plugin |
| 5 | Reinstall | Entitlements, Info.plist / AndroidManifest changes, app id, signing, icons on mobile | New dev build installed | Platform tooling (often on a worker) |

The CLI classifies every change before acting:

- File → owner mapping: frontend graph (Vite) → level 1/2; `tureen.json`
  diff → level 3 unless it touches fields marked `requiresReinstall`; plugin
  source globs → level 4; platform config files → level 5.
- The decision and reason are printed and emitted as an event
  (`dev:update {level, reason, files, durationMs}`) so agents can verify it.
- Never escalate silently: a level 5 change prompts (or fails with
  `--no-reinstall`).

## Architecture

```mermaid
flowchart LR
  subgraph Host["Developer machine"]
    E["Editor / agent"] --> FS["Files"]
    FS --> V["Vite dev server<br/>(loopback)"]
    FS --> D["Session daemon<br/>change classifier"]
    D <--> V
  end
  subgraph Dev["Device: dev runtime"]
    P["Loopback proxy<br/>127.0.0.1:random + token"] --> W["WebView"]
    B["Dev bridge"]
  end
  D <-- "encrypted tunnel<br/>(paired channel)" --> P
  D <-- "control + events" --> B
```

- **Local desktop**: the dev runtime loads `http://localhost:<vite>` directly.
- **Other devices**: the dev runtime starts a loopback proxy on the device and
  loads `http://127.0.0.1:<port>/`. The proxy forwards HTTP and the HMR
  WebSocket through the authenticated tunnel to the host's Vite server.
  - Loopback is a secure context for the WebView, so modern web APIs work.
  - Vite never listens on the LAN.
  - No ATS / cleartext-traffic exceptions for LAN IPs are needed on mobile.
  - The proxy only accepts connections that present the per-session token
    injected by the runtime, and only from the runtime's WebView.
- Vite integration through `@tureen/vite`: configures `server.hmr` for the
  proxy path, injects the SDK shim and dev overlay, and reports HMR results to
  the daemon.

### Transfer efficiency

- Modules are fetched on demand by Vite's normal module graph; only changed
  modules are re-fetched.
- The tunnel compresses responses (zstd) and the device keeps a
  content-addressed module cache so reconnects and reloads reuse unchanged
  modules (ETag = content hash).
- Multiple devices are served from the same Vite transform cache; per-device
  cost is transfer only.

### Resilience

- Reconnect with exponential backoff; on reconnect the device sends its module
  hashes and receives only differences.
- Build errors show Vite's overlay on every device and are reported to the
  daemon as structured errors with source-mapped locations.
- If an update crashes the page (uncaught error during HMR apply, white
  screen detected by the bridge), the runtime offers rollback to the previous
  module set (level-2 reload of the last known good version) — see
  [TESTING](../agents/TESTING.md#checkpoints-and-time-travel).

## Multi-device fan-out

```sh
tureen dev --devices macbook,ipad,android
tureen dev --all
```

- One Vite server, one daemon, N tunnels.
- Each device reports `update-applied` with timing; the CLI prints a per-device
  line and the JSON stream includes every result.
- A failing device does not block others.

## Native components during development

- Sidecar extensions in dev are supervised processes, not hot-swapped
  in-flight ([PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#development-loop-and-version-negotiation)).
  After the author rebuilds a package binary and runs `tureen plugin lock`,
  the dev runtime verifies the new hashes, stops the old sidecar generation
  (cancelling its calls) and starts the new one on the next call; the WebView
  stays open.
- On desktop, in-process native plugins in dev runtimes are loaded as shared
  libraries and can be reloaded on change (level 4 without restarting the
  WebView where the OS and plugin state allow it). The loader is **not
  implemented**; no native plugin is loaded by the dev runtime today.
- On iOS, loading new native code at runtime is not allowed for distributed
  apps and is not attempted. Native changes require a rebuild and reinstall
  through Xcode tooling on a macOS worker (level 5).
- On Android, native changes require a new APK install (level 5).

## Preview runtime (install once, open many projects)

Inspired conceptually by Expo Go; the dev runtime packaged as an installable
app.

| Profile | Contents | Use |
|---|---|---|
| `minimal` | Core + dev bridge | Pure web UI projects |
| `standard` | `standard` modules + dev bridge | Most apps |
| `full` | All official modules + dev bridge | Exploration |
| `custom` | Project-specific dev build including its native plugins | Apps with custom native code |

Flow: start `tureen dev`, scan the QR shown in the terminal with the Preview
app (or pick the project announced on the LAN), the app pairs, opens the
project, and stays connected. Switching projects does not reinstall anything.

The project manifest declares required modules; Preview refuses to open a
project whose modules it lacks and explains which profile or custom dev build
is needed.

### Platform distribution of Preview

| Platform | Plan | Constraint |
|---|---|---|
| Android | APK from GitHub Releases, optionally a store listing later | Sideloading requires user consent |
| iOS / iPadOS | **Developer-signed private build** produced on the developer's macOS worker (default); TestFlight distribution as an option | App Review guideline 4.7.2 forbids exposing native APIs to downloaded HTML5/JS mini apps without Apple's permission; a public App Store Preview client is therefore not planned |
| macOS | Signed and notarized app | Gatekeeper |
| Windows | Signed executable / MSIX | SmartScreen reputation |
| Linux | AppImage / tarball | WebKitGTK system dependency |

Preview is never required to run production apps; it is a development tool.

### Linux local Preview

Build the `preview` CMake target on a Linux build worker. Select
`-DTUREEN_PREVIEW_PROFILE=minimal|standard|full` (default: `full`).
Distribute the resulting `tureen-preview-<profile>.tar.gz` to a Linux
machine of the same architecture with the matching WebKitGTK installed.
Extract once and run `./tureen-preview <trusted-project-directory>` from
the extracted directory. Stop it and give it a different directory to
switch projects. Do not use it to open untrusted downloads.

The tarball includes the CLI, a profile-specific dev bridge runtime and
notices, not the project. The launcher uses the bundled runtime, reads
static files or a declared loopback dev server and does not start Vite.
It checks module settings, Linux capability permission prefixes and native
plugin declarations before opening the app. Manifest reload repeats the
profile check. Custom native plugins need a separate custom build.

**VERIFIED** on Linux x64: the same extracted minimal Preview opened two
projects. The test also checked module and plugin refusals and the
standard/full profile gates ([results](../../runtime/results/linux/packages.txt)).

When built with the Linux pairing transport, the same archive also
contains a separate device receiver. Pass the decoded one-time offer
to `tureen-preview --pair` on standard input, confirm at both ends, then
run `tureen-preview --serve APP_ID IPv4:PORT`. On the paired host, run
`tureen dev --devices IPv4:PORT` in the project directory. The receiver
previews the project's public static frontend and its live updates, not
native modules: remote content does not inherit the local runner's profile.
Use `tureen-preview --forget APP_ID HOST_PIN` to remove device-side trust.
A build without pairing returns exit 4 for these commands. There is
no unauthenticated fallback. Remote Vite WebSocket proxying and mobile
Preview distribution are **not implemented** here.

## Implementation status (Phase 4)

Phase 4 implements levels 1 to 3 for the local desktop on Linux
([results](../../runtime/RESULTS.md#phase-4)). Multi-device fan-out, the
loopback proxy, levels 4 and 5 and the Preview runtime belong to Phase 7.

| Part | Status |
|---|---|
| Change detection | `tureen dev` scans the project every 50 ms (modification time and size). Hidden entries, `node_modules` and Vite's `*.timestamp-*` files are skipped; at most 20,000 files are watched. |
| Level 1 without a dev server | A changed stylesheet linked by the page is swapped in place (new `?tureen-t=` query). Any other change is level 2. |
| Level 1 with Vite | Vite applies HMR itself. The dev bridge reads the result from the `[vite] hot updated:` messages of Vite's client, so no `@tureen/vite` plugin is needed yet. The plugin is **not implemented**. |
| Level 2 | Static mode: the runtime reloads every window. Vite mode: Vite decides; the page reports the new load. |
| Level 3 | A change to `tureen.json` makes the dev runtime re-read the manifest (windows, capabilities, CSP) and recreate the windows. Fields that need a reinstall do not exist yet on desktop. |
| Update events | `update` NDJSON events and `tureen updates` carry `seq`, `level`, `reason`, `files`, `ok`, `ms` (file write to the page confirming the update) and `detectMs`. |
| Platforms | Linux **VERIFIED**. macOS: `tureen dev --detach`, `tureen snapshot` and `tureen session stop` pass a smoke test on a hosted runner (**VERIFIED** on a hosted runner); Vite and live reload timing are **UNVERIFIED**. Windows: `tureen dev` runs over a per-user named pipe with the WebView2 dev runtime and passes the same smoke test on a hosted runner (**VERIFIED** on a hosted runner, [results](../../runtime/RESULTS.md#windows-dev-loop)); Vite on Windows is **UNVERIFIED**. |

Measured on the Linux builder (Xvfb, WebKitGTK 2.54.3), 50 CSS edits per
mode, time from the write to the change being visible in the page:
p95 55.8 ms without a dev server and 14.1 ms with Vite 7
([details](../../runtime/RESULTS.md#phase-4)). This is one builder under
Xvfb, not the reference machine of the
[benchmark methodology](../BENCHMARK_METHODOLOGY.md).

## Acceptance criteria (P0 local, P1 LAN)

- CSS-only change visible in the local desktop window in under 500 ms (p95)
  on the reference machine.
- Same change visible on a LAN device in under 1 s (p95) on a reference
  Wi-Fi setup.
- No reinstall for any change classified as level 1–3.
- Every update emits an event with level, files and timings.
- Disconnect and reconnect within 30 s recovers without user action.
