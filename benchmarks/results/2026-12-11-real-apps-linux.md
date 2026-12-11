# Tureen versus Tauri v2: real apps on Linux

**VERIFIED on one Linux machine per app, partial port:** a Tureen port
of [Pomotroid](https://github.com/Splode/pomotroid) produced a
1,274,828 B deb, against 9,929,678 B for the upstream Tauri build and
5,204,436 B for the size-optimized Tauri build. Its median idle PSS was
304,246 KiB, against 318,276.5 KiB and 314,123 KiB. Both registered size
and memory gates were met. The Tauri project needed a 4.67 GB debug
`target/` and a 1.99 GB release `target/`; the Tureen project compiled
nothing and occupied 12.97 MB with its outputs. A frontend edit took a
median 5.4 s to repackage with Tureen and 34.6 s with Tauri.

These numbers describe **a partial port**, not the upstream app. The port
drops global shortcuts, the WebSocket server, the updater and most window
controls, and it replaces SQLite with the key-value store. Tureen has no
equivalent for the first three. The port needed 699 non-blank lines of
TypeScript, configuration and build glue, plus two workarounds for runtime
gaps. `tureen migrate` mapped 2 of 92 findings for this app, and it
stopped with an error on CC Switch. Floral Notepaper and CC Switch were
measured with Tauri only; no comparison follows for them.

## Setup

[Registered protocol](../real-apps/protocol.md), committed before the
first measurement and corrected before any app was measured (runtime
profile `full`, command name `record`, updater-artifact override). The
harness is [`benchmarks/real-apps/`](../real-apps/); each run fetched the
app at its pinned commit. [Machine-readable results](2026-12-11-real-apps-linux.json).

Every run used one disposable builder: Debian 13, Linux 6.18, x86-64 AMD
EPYC, 4 vCPU, 7,964 MiB RAM, 16.7 GB ext2/ext3-family disk with about
9.2 GB free, GCC 14.2.0, GTK 3.24.49, WebKitGTK 2.54.3 under Xvfb in a
private D-Bus session. Node 22.24.0 (SHA-256 checked), npm 10.9.9,
rustup 1.28.2. No `RUSTC_WRAPPER` was set. Builds and launches ran with
the network namespace isolated. Core exclusivity and power mode are
unverified. Tureen 0.6.0 with a `full` runtime from a local origin signed
with a throwaway key.

| App | Commit | Rust | Tauri crate / CLI | Rust lines (files) | Frontend lines (files) | `generate_handler!` entries | Tauri plugins |
|---|---|---|---|---:|---:|---:|---|
| Pomotroid | `dda06e6` | 1.100.1 | 2.11.2 / 2.11.2 | 5,281 (18) | 5,765 (38) | 25 | dialog, global-shortcut, log, notification, opener, updater |
| Floral Notepaper | `8b624e0` | 1.100.1 | 2.11.5 / 2.10.1 | 16,821 (23) | 11,964 (78) | 45 | autostart, cli, clipboard-manager, dialog, global-shortcut, opener, single-instance |
| CC Switch | `deb12b5` | 1.95.0 (pinned) | 2.10.3 / 2.12.4 | 410,267 (492) | 180,052 (585) | 118 | deep-link, dialog, log, opener, process, single-instance, store, updater, window-state |

Lines are non-blank lines under `src-tauri/src` and the frontend `src`,
counted by [`inventory.py`](../real-apps/inventory.py). It skips
generated directories, such as Pomotroid's `src/paraglide`. All three
licenses are MIT.

## Pomotroid: Tureen port versus Tauri

Run of harness commit `028181d`. In this run each edit series ran before
the launch series; later runs launch first. Repeated cells are
**median / nearest-rank p95 (min–max; n)**; other cells are single
observations. Times in ms, sizes in bytes unless marked.

| Metric | Tureen (port) | Tauri default | Tauri optimized |
|---|---:|---:|---:|
| `npm ci` (ms) | 1,736 | 2,417 | — |
| `node_modules`, allocated | 186,789,888 | 186,789,888 | — |
| Cold debug build (ms) | Not applicable | 77,765 | Not measured |
| Debug `target/`, allocated | Not applicable | 4,666,261,504 | Not measured |
| Cold release package (ms) | 5,599 | 170,604 | 169,982 |
| Release `target/`, allocated | Not applicable | 1,986,834,432 | Not measured |
| Incremental release package (ms) | 5,435.0 / 5,710.8 (5,330.9–5,729.2; 30) | 34,572.3 / 35,710.8 (33,122.7–35,729.7; 30) | Not measured |
| Project tree without `node_modules` and `target/`, allocated | 12,967,936 | 13,266,944 | — |
| Project footprint (tree + debug + release `target/`), allocated | 12,967,936 | 6,666,362,880 | — |
| `.deb` | 1,274,828 | 9,929,678 | 5,204,436 |
| Extracted package, allocated | 2,355,200 | 29,573,120 | 10,727,424 |
| Executable | 1,334,656 | 29,397,176 | 10,552,552 |
| App archive (`.tpak`) | 988,660 | None | None |
| First launch, uncontrolled cache, FCP (ms) | 608.7 / 638.1 (591.5–794.5; 30) | 687.0 / 808.7 (664.0–888.8; 30) | 670.2 / 699.6 (657.8–701.1; 30) |
| Warm launch, FCP (ms) | 605.5 / 635.0 (589.4–684.4; 30) | 680.8 / 728.3 (663.7–732.0; 30) | 668.2 / 689.2 (659.1–700.1; 30) |
| Idle process-tree PSS (KiB) | 304,246 / 305,658 (266,545–308,856; 30) | 318,276.5 / 319,696 (309,822–322,449; 30) | 314,123 / 315,080 (310,820–315,325; 30) |
| Idle process-tree RSS (KiB) | 468,200 / 470,896 (373,556–474,484; 30) | 481,896 / 483,116 (455,796–486,680; 30) | 479,294 / 480,200 (476,344–480,452; 30) |

Global tools, not part of the project footprint: Cargo home 1,233,666,048
B and rustup home 628,731,904 B for Tauri; the Tureen store 1,400,832 B and
the stripped CLI 2,535,424 B for Tureen. Node (212,426,752 B) is needed by
both. The Tureen cold package ran with a populated store; its first build
into an empty store took 5,597 ms. Both hosts run the same SvelteKit
build inside these times.

### Ratios and gates

Tureen divided by Tauri. Brackets are bootstrap 95% intervals of the
difference of medians (Tureen minus Tauri), 10,000 resamples, seed 10.

| Metric | Gate | Versus default | Versus optimized |
|---|---|---|---|
| `.deb` | ≤ 1.10 | 0.128, met | 0.245, met |
| Idle PSS | ≤ 1.10 | 0.956 [−14,382, −13,639 KiB], met | 0.969 [−10,177, −9,522 KiB], met |
| Project footprint, allocated | ≤ 0.20 | 0.002, met | Not measured |
| Incremental release package | ≤ 0.50 and interval excludes zero | 0.157 [−29,450, −28,677 ms], faster | Not measured |
| First paint, first launch | Descriptive | 0.886 [−93.7, −63.6 ms] | 0.908 [−70.8, −51.2 ms] |
| First paint, warm launch | Descriptive | 0.889 [−92.2, −59.1 ms] | 0.906 [−69.3, −50.4 ms] |
| Cold release package | Descriptive | 0.033 | 0.033 |

Every gate is labeled **partial port**. The memory and first-paint
results compare a port whose backend runs as JavaScript in the main
WebView with a Rust backend that uses SQLite.
Tauri creates the window hidden and Pomotroid shows it from the page;
Tureen shows it at once. So first paint is not a like-for-like startup
measure. Both builds showed the timer, counted down after a click on
the play button, and opened the settings window after a click on its
button ([screen captures](#evidence)). That is the full extent of the
functional check.

### Where Tureen lost or could not compete

- **Feature parity.** The upstream app has global shortcuts, an optional
  WebSocket server, an updater, and frameless window controls: drag,
  resize, minimize, maximize, fullscreen, always on top, hide to tray.
  Tureen 0.6 has no global-shortcut, server or window
  show/hide/minimize/maximize/fullscreen/drag/always-on-top operations.
  The port logs these calls as no-ops. **Not implemented** in Tureen.
- **Migration effort.** The Rust backend (25 commands, 5,281 lines) was
  rewritten as 490 lines of TypeScript. Tauri needed no port.
- **`tureen migrate`.** On Pomotroid it mapped 2 of 92 findings and
  marked 90 for manual work. It withheld all permissions, and it set
  `frontend.root` to the build directory rather than the project. On
  Floral Notepaper it mapped 14 of 138. On CC Switch it stopped with
  `E_MIGRATE windows[0].title: expected a non-empty string`; Tauri
  accepts an empty title.
- **Runtime profile.** The port needs `store`, `log` and `tray`. They
  exist only in the `full` profile, not in `standard`.

### Parity gaps of the Pomotroid port

| Upstream feature | Port status |
|---|---|
| Timer engine (Rust thread) | Ported to TypeScript in the main window; it stops when that window closes. Drift correction ported; accuracy under WebView timer throttling **UNVERIFIED** |
| Settings and sessions in SQLite | Ported to the Tureen `store` (`pomotroid` store, JSON values). Existing user data is not migrated |
| Statistics queries | Ported from the SQL to TypeScript over the session list; equivalence **UNVERIFIED** beyond the screen captures |
| Themes and custom themes directory with file watching | Ported with `fs.readDir` and `fs.watch` |
| Audio cues (rodio) and custom audio files | Ported to HTML `Audio` in the WebView; custom files copied under `$APPDATA/audio`. Playback **UNVERIFIED** (no audio device on the builder) |
| Tray icon with progress dial and menu | Ported with a canvas-drawn PNG and `tray.set`; off by default; **UNVERIFIED** without a status-notifier host |
| Notifications | Ported to `notification.show` |
| Global shortcuts | **Not implemented** in Tureen; `shortcuts_reload` is a logged no-op |
| WebSocket server | **Not implemented** in Tureen; dropped |
| Updater (`check_update`, `install_update`) | Not ported; check returns no update |
| Window show/hide, minimize, maximize, fullscreen, drag, resize drag, always on top, minimize to tray | **Not implemented** in Tureen; logged no-ops |
| Hidden window until ready, minimum size, background color, frameless title bar | Not available in `tureen.json`; window shown immediately with system decorations where a window manager exists |
| Resize events | Not exposed; listener never fires |
| `open_log_dir` | Not ported; logged no-op |
| macOS accessibility check | Returns true; Linux only |
| Log files (`tauri-plugin-log`) | Replaced by `log.write`; file location differs |

### Port friction

1. **No SPA fallback and `/index.html` routing.** Tureen serves files and
   appends `index.html` only to paths ending in `/`, and it loads the main
   page as `/index.html`. SvelteKit's router then rendered its 404 page.
   The port copies `index.html` into `settings/` and `stats/` and rewrites
   the address to `/` before the router starts.
2. **Inline scripts and CSP.** Tauri adds hashes of inline scripts to the
   CSP at build time. Tureen sends the `tureen.json` CSP unchanged, so the
   SvelteKit bootstrap script would be blocked. The port moves it into a
   file after the build
   ([`externalize-inline.mjs`](../real-apps/pomotroid/externalize-inline.mjs)).
3. **Module aliasing beats import rewriting.** Resolving
   `@tauri-apps/api/*` and the plugin packages to shim modules in
   `vite.config.js` left all 38 upstream frontend files unchanged.
   `tureen migrate --write` rewrites imports file by file and handles only
   single-name static imports.
4. **Events between windows.** The timer runs in one window; other windows
   send commands with `event.emit` and a `target`, and the main window
   answers with broadcast events. A Rust backend shared by all windows
   needs no such routing.
5. **SDK source.** The port copies `sdk/api/src` from this repository
   into the app tree rather than adding a package dependency, so the
   frontend lockfile stays unchanged.
6. **Build-time downloads.** Pomotroid's Paraglide build fetches plugins
   from a CDN. Both hosts ran one untimed networked build first; the timed
   builds used the cache.

## Floral Notepaper: Tauri only

Run of harness commit `f86e5a6`, complete. No Tureen port exists, so
these are Tauri observations only. They show what a Tauri project of
this size costs on this builder; they support no Tureen claim.

| Metric | Tauri default | Tauri optimized |
|---|---:|---:|
| `npm ci` (ms) | 2,991 | — |
| `node_modules`, allocated | 235,929,600 | — |
| Cold debug build (ms) | 81,379 | Not measured |
| Debug `target/`, allocated | 4,881,362,944 | Not measured |
| Cold release package (ms) | 181,296 | 186,029 |
| Release `target/`, allocated | 2,157,088,768 | Not measured |
| Incremental release package (ms) | 38,942.1 / 40,714.9 (37,273.6–42,783.4; 30) | Not measured |
| Project tree without `node_modules` and `target/`, allocated | 93,487,104 | — |
| Project footprint (tree + debug + release `target/`), allocated | 7,131,938,816 | — |
| `.deb` | 22,753,926 | 18,582,756 |
| Extracted package, allocated | 40,824,832 | 22,798,336 |
| Executable | 40,735,488 | 22,711,816 |
| First launch, uncontrolled cache, FCP (ms) | 450.2 / 484.6 (439.4–534.3; 30) | 446.4 / 472.9 (406.3–522.6; 30) |
| Warm launch, FCP (ms) | 450.9 / 466.5 (409.0–475.8; 30) | 444.6 / 470.0 (404.4–487.7; 30) |
| Idle process-tree PSS (KiB) | 672,263 / 675,051 (630,723–676,635; 30) | 668,477.5 / 670,812 (625,830–671,229; 30) |
| Idle process-tree RSS (KiB) | 1,131,000 / 1,134,144 (1,069,252–1,136,192; 30) | 1,129,190 / 1,131,812 (962,936–1,133,048; 30) |

Global tools: Cargo home 1,179,639,808 B, rustup home 628,727,808 B.
The project tree includes the shallow Git metadata of the checkout, as
for every app. The upstream frontend build fetches a contributor list
and falls back to a bundled list without network; the timed builds used
the fallback.

## CC Switch: Tauri only

Run of harness commit `f86e5a6`, **incomplete**: the builder lost its
connection during the 14th edit sample, after 76 minutes. The optimized
build and 16 edit samples are Missing. Sample 14 took 613,172 ms against
188,835–208,129 ms for the other 13; the cause is unknown and the sample
is reported as recorded. Two earlier attempts were also lost and are not
used. The upstream setting `bundle.createUpdaterArtifacts` was turned off,
because it needs a signing key. No Tureen port exists; these are Tauri
observations only.

| Metric | Tauri default |
|---|---:|
| `pnpm install --frozen-lockfile` (ms) | 1,974 |
| `node_modules`, allocated | 391,380,992 |
| Cold debug build (ms) | 170,230 |
| Debug `target/`, allocated | 4,809,375,744 |
| Cold release package (ms) | 312,427 |
| Release `target/`, allocated | 2,311,684,096 |
| Incremental release package (ms) | 195,864.5 / 613,172.4 (188,835.3–613,172.4; 14 of 30) |
| Project tree without `node_modules` and `target/`, allocated | 136,511,488 |
| Project footprint (tree + debug + release `target/`), allocated | 7,257,571,328 |
| `.deb` | 23,039,362 |
| Extracted package, allocated | 55,390,208 |
| Executable | 55,265,520 |
| First launch, uncontrolled cache, FCP (ms) | 437.0 / 472.3 (398.5–484.3; 30) |
| Warm launch, FCP (ms) | 442.6 / 478.2 (396.3–504.8; 30) |
| Idle process-tree PSS (KiB) | 319,577 / 320,508 (316,051–320,529; 30) |
| Idle process-tree RSS (KiB) | 447,640 / 449,036 (435,700–449,092; 30) |

Global tools: Cargo home 1,450,483,712 B, rustup home 643,600,384 B,
pnpm 10.12.3 through Corepack. The edit series ran after the launches in
this run. Its summary was computed from the recorded lines after the job,
because the builder was lost before its own summary step.

## Caveats

- One builder per app and one run per app. Different apps ran on
  different builders of the same type, so cross-app comparisons are
  weak.
- Earlier attempts failed on harness defects (missing ALSA headers,
  invoke-handler detection, launch directories) or lost their builder
  connection. None of them is used and no samples are pooled. Each
  published run is one job; cells without data say Missing.
- Idle memory includes all WebKit processes. Most of it is WebKitGTK in
  both hosts.
- Cold builds are single observations with warm OS caches.
- The deb sizes include upstream assets: Pomotroid's sounds and fonts are
  in both packages.
- Windows and macOS were not measured. Nothing here applies to them.

## Evidence

Pomotroid screen captures for each host, ten seconds after launch, three
seconds after a click on play and three seconds after a click on
settings: Tureen
[launch](2026-12-11-real-apps-linux/pomotroid-tureen-launch.png),
[play](2026-12-11-real-apps-linux/pomotroid-tureen-play.png),
[settings](2026-12-11-real-apps-linux/pomotroid-tureen-settings.png);
Tauri
[launch](2026-12-11-real-apps-linux/pomotroid-default-launch.png),
[play](2026-12-11-real-apps-linux/pomotroid-default-play.png),
[settings](2026-12-11-real-apps-linux/pomotroid-default-settings.png).
The Floral Notepaper and CC Switch captures showed their main windows. Build logs and raw JSON lines
stayed with the builder artifacts; the JSON summary includes every
metric, including those not in the tables.
