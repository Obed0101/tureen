<p align="center">
  <img src="assets/brand/tureen-mark.png" alt="Tureen logo" width="140" height="140">
</p>

<h1 align="center">Tureen</h1>

<p align="center"><strong>Web apps, natively served.</strong><br>
Desktop and mobile apps on the system WebView, packaged with a prebuilt
runtime instead of a per-app native build.</p>

<p align="center">
  <a href="https://github.com/Obed0101/tureen/actions/workflows/runtime.yml"><img alt="runtime CI" src="https://github.com/Obed0101/tureen/actions/workflows/runtime.yml/badge.svg?branch=main"></a>
  <a href="https://github.com/Obed0101/tureen/actions/workflows/docs.yml"><img alt="docs CI" src="https://github.com/Obed0101/tureen/actions/workflows/docs.yml/badge.svg?branch=main"></a>
  <a href="#license"><img alt="License: MIT OR Apache-2.0" src="https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-2F6F62"></a>
  <img alt="Status: pre-release" src="https://img.shields.io/badge/status-pre--release-E07A3F">
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#coming-from-tauri">Coming from Tauri</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#measured-so-far">Benchmarks</a> ·
  <a href="#how-tureen-compares">Comparison</a> ·
  <a href="#platform-status">Platform status</a> ·
  <a href="#faq">FAQ</a>
</p>

> [!WARNING]
> **Pre-release. There is no signed release of the CLI, runtime or SDK yet.**
> Linux works end to end. On Windows and macOS the runtime passes its
> self-tests on GitHub-hosted CI runners, not yet on user machines, and
> several desktop services are not implemented there. Android and iOS
> have not run on a phone. The [platform status](#platform-status) table
> has the details.

## Why Tureen

Tauri showed that the system WebView gives small, efficient apps. The
costs that remain fall mostly on the developer: a native compiler and
platform SDKs for every app, cold builds measured in minutes, and
`target/` directories of several gigabytes per project
([sources](specs/research/TAURI_COMMUNITY_ANALYSIS.md)).

Tureen tests a different split. **The app is data; the runtime is a
prebuilt, shared, signed host.** Most apps only need windows, files,
dialogs, menus and a few more modules, so they should not need to compile
native code at all. Your frontend is packaged next to a runtime that was
built once, verified, and stored in a global content-addressed cache.

Every development capability (live reload, inspection, tests, device
pairing, remote build workers) goes through one versioned protocol. The
same operation registry generates the TypeScript SDK, the CLI's `--json`
output, the MCP tools and the reference docs, so a person and a coding
agent drive the app the same way.

## Coming from Tauri?

Tureen keeps the parts of a Tauri app that already fit: the frontend, the
window settings and the capabilities. The CLI and an agent skill do the
mechanical part of a port, and tell you what is left.

1. **Give your coding agent the skill.** Copy
   [`skills/tureen-port-from-tauri`](skills/tureen-port-from-tauri/SKILL.md)
   (`SKILL.md` and `references/` with
   [`mapping.md`](skills/tureen-port-from-tauri/references/mapping.md),
   [`rust-to-cpp.md`](skills/tureen-port-from-tauri/references/rust-to-cpp.md)
   and [`pitfalls.md`](skills/tureen-port-from-tauri/references/pitfalls.md))
   into the skills directory your agent reads.
2. **Run the migration commands**, or let the agent run them:

   ```sh
   tureen migrate --from tauri ./my-app --report  # read-only inventory
   tureen migrate --from tauri ./my-app --write   # tureen.json, tureen-shim/, Vite alias
   npm install && tureen dev                      # the unchanged frontend runs on the shims
   # port each Rust command in tureen-shim/commands.ts
   tureen migrate --from tauri ./my-app --check   # exit 0 when nothing is pending
   ```

   With Vite, the frontend keeps its `@tauri-apps/*` imports: `--write`
   resolves them to TypeScript shims in `tureen-shim/` that keep Tauri's
   call shapes. `--report` (add `--json` for agents) marks every command,
   `invoke` call, event, plugin, capability, window option and native Rust
   construct as `mapped`, `partial`, `manual` or `not-implemented`, with
   the file, the line and what to do. `--check` lists what is still
   pending, so nothing is missed. `--stubs` generates operation
   definitions, C++ handler skeletons and typed wrappers for commands that
   need native code.
3. **Ask the agent:** "Port this Tauri app to Tureen."

The automatic part covers configuration, frontend imports, plugin calls
with a Tureen module and typed command skeletons. On six open-source Tauri
apps, the report classified 8% to 47% of the items as `mapped`, and 38% to
74% as `mapped` or `partial`
([coverage](docs/guides/migrating.md#coverage-on-real-apps)); these
numbers measure the analysis, not a working port. Command bodies and other
Rust code are ported by hand, and some plugins (global shortcuts, SQL,
autostart) and window options have no Tureen equivalent yet. In the one
[real-app port](benchmarks/results/2026-12-11-real-apps-linux.md),
Pomotroid, 25 Rust commands became 490 lines of TypeScript. Details are in
the [migration guide](docs/guides/migrating.md).

## Quick start

There is no published release yet, so today you build the CLI and the
dev runtime from source on Linux (Debian 13 or Ubuntu 24.04 with a
desktop session). Use a disposable machine or container if you prefer not
to install build dependencies on your own system.

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config \
  libwebkit2gtk-4.1-dev libsoup-3.0-dev libssl-dev zlib1g-dev
git clone https://github.com/Obed0101/tureen.git && cd tureen
cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
export PATH="$PWD/build:$PATH"
```

Then create an app and start the dev loop:

```sh
tureen create my-app --template vanilla   # or: --template vite, then npm install
cd my-app
tureen dev                                # window with live reload; Ctrl+C stops it
```

Edit `web/style.css` while `tureen dev` runs and the window updates. From
a second terminal, `tureen snapshot` shows the page as an agent sees it,
and `tureen mcp serve --stdio` hands the same session to a coding agent.
`tureen doctor` explains what is missing when something does not start.
`tureen build` packages the app without compiling anything, but it needs
a signed runtime origin; until the first release you set one up yourself
([packaging](docs/guides/packaging.md)).

After the first signed release, the CLI installs with a checked script,
`npx tureen`, `.deb`, `.rpm`, AUR or Nix; each method's test status is in
the [installation guide](docs/guides/installing.md). The release will not
include the dev runtime at first, so `tureen dev` keeps needing a source
build for now.

Next: [your first app](docs/guides/getting-started.md) ·
[CLI reference](docs/guides/cli.md) ·
[configuration](docs/guides/configuration.md) ·
[modules](docs/guides/modules.md) ·
[native extensions](docs/guides/native-extensions.md) ·
[packaging](docs/guides/packaging.md) ·
[testing](docs/guides/testing.md)

## How it works

```mermaid
flowchart LR
  subgraph You["Your project"]
    F["Frontend<br/>(HTML, CSS, TS, Vite)"]
    C["tureen.json<br/>windows, capabilities"]
  end
  subgraph Store["Global store (signed, content-addressed)"]
    R["Prebuilt runtime<br/>per target and profile"]
  end
  subgraph App["Packaged app"]
    H["Runtime host<br/>bridge, capability checks, modules"]
    W["System WebView<br/>WebKitGTK · WebView2 · WKWebView · Android WebView"]
  end
  F -- "tureen build<br/>(no compiler)" --> App
  C --> App
  R -- "verified copy" --> App
  W <-- "custom scheme + message handlers<br/>no listening socket" --> H
  CLI["tureen CLI --json<br/>and MCP server"] -. "dev session only" .-> H
```

- **Production.** The packaged app is the prebuilt host plus your assets
  and manifest. Assets load through a custom scheme and calls go through
  the engine's message handlers, so the app opens no listening socket.
  Every call is checked in native code against the capabilities granted
  to that window and origin.
- **Development.** `tureen dev` runs a dev build of the same host with a
  control socket that only the CLI and the MCP server use. Development
  code is compiled out of release runtimes, and CI checks that it is.

More: [architecture overview](ARCHITECTURE.md) ·
[IPC](specs/core/IPC.md) ·
[runtime distribution](specs/core/RUNTIME_DISTRIBUTION.md).

## Highlights

Each item says how far it is verified; **VERIFIED** means a recorded run
with evidence in [`runtime/results/`](runtime/results/).

- **System WebView, no bundled browser.** WebKitGTK on Linux, WebView2 on
  Windows, WKWebView on macOS and iOS, Android WebView. The minimal
  release runtime is 637,144 B stripped on Linux, not counting the system
  WebView ([sizes](runtime/RESULTS.md#phase-6)).
- **No Rust, and no C++ compiler to package an app.** `tureen build` runs
  your frontend build, then packs it with a prebuilt runtime from the
  store into tar.gz, deb, rpm or AppImage (zip, NSIS and MSI layouts for
  Windows). **VERIFIED on Linux:** an unprivileged client with no shell or
  compiler fetched the runtime from a signed origin and packaged an app
  ([report](benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md#product-10-decisions)).
  Not yet shown on a Windows or macOS host. Native extensions are optional
  sidecar processes with a package manifest, lockfile v2 pins and generated
  TypeScript bindings ([guide](docs/guides/native-extensions.md)); the
  in-process [C ABI](specs/decisions/0011-plugin-c-abi-v1.md) is reserved
  for later.
- **A prebuilt, signed runtime.** Runtimes are downloaded once into a
  per-user store, checked against minisign signatures and BLAKE3 hashes,
  shared by every project and garbage-collected under a size budget.
  Tampered blobs, manifests and signatures are rejected (**VERIFIED** on
  Linux). Builds from the same inputs are byte-identical. The signing
  pipeline has only been rehearsed with a throwaway key.
- **Native extensions without forking the runtime.** A sidecar package is
  declared in `tureen.json`, pinned by size and BLAKE3 in `tureen.lock`,
  validated against the same capability and scope model as core modules
  and called from generated TypeScript bindings. The C++ helper
  ([`sdk/cpp/tureen_sidecar.hpp`](sdk/cpp/tureen_sidecar.hpp)) and the
  [hello example](examples/native-extensions/hello/README.md) exercise JSON
  calls, input streams, output streams, events and whole bytes end to end in
  WebKitGTK on Linux and in a packaged WebView2 self-test on Windows
  (M1/M2 **VERIFIED** on Linux and Windows; macOS WKWebView upload engine and
  real Apple notarization **UNVERIFIED**).
- **An agent-ready dev loop.** `tureen mcp serve --stdio` exposes 27 MCP
  tools (logs, snapshots with element refs, actions, eval, screenshots,
  tests, edits) in about 4,400 tokens of schema. A scripted client
  created an app, found an injected fault, failed a test, repaired it and
  passed, through the CLI and through MCP; the official Python and Go MCP
  SDKs both connect (**VERIFIED** on Linux,
  [Phase 8](runtime/RESULTS.md#phase-8)). That checks the tools, not how
  well a given model uses them.
- **Live reload, with devices in the design.** CSS edits show in the
  window with a p95 of 55.8 ms from static files and 14.1 ms through Vite
  (**VERIFIED** on Linux under Xvfb). Pairing by QR or USB over pinned
  mutual TLS 1.3 is implemented; a two-window Linux test reached 122.2 ms
  p95. **Not yet run on a phone** ([Phase 7](runtime/RESULTS.md#phase-7)).
- **Security model first.** No listening sockets in production
  (**VERIFIED** on Linux for the sampled processes), capabilities bound to
  windows and origins, `tureen permissions explain` that says why a call
  was denied, 17 fuzz targets, sanitizer runs, SBOMs and an updater that
  rolls back when the new version fails to load. **No independent audit
  yet** ([scope](specs/security/AUDIT_SCOPE.md),
  [security model](specs/security/SECURITY_MODEL.md)).
- **14 standard modules** (`fs`, `dialog`, `clipboard`, `shell`,
  `notification`, `menu`, `tray`, `http`, `store`, `updater` and more),
  with a generated [TypeScript API](docs/reference/README.md). Desktop
  services are implemented on Linux, Windows and macOS; on Windows and
  macOS they have run only on hosted CI runners
  ([results](runtime/RESULTS.md#phase-6)).
- **Migration report.** `tureen migrate` reads a Tauri or Electron project
  and lists what it converts and what it cannot
  ([guide](docs/guides/migrating.md)).

## Measured so far

One workload is compared: a matched `hello` app against Tauri v2 on
**Linux, without a GPU, under Xvfb**, following the
[registered protocol](benchmarks/hello/protocol.md). Read the
[full report](benchmarks/results/2026-12-11-tureen-vs-tauri-linux.md)
before quoting any number: it lists the deviations and what was not
measured (GPU machines, cold start, loaded memory, CPU and energy,
Windows, macOS, phones). Tauri "optimized" uses a shared Cargo target,
`opt-level = "z"`, LTO, stripping, `panic = "abort"` and one codegen
unit. Each Tauri profile was compared on its own machine (A and B).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/installer-size-dark.svg">
  <img alt="Installer size (.deb): Tureen 225,168 B, Tauri default 3,108,582 B, Tauri optimized 1,434,604 B" src="assets/readme/installer-size-light.svg" width="760">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/idle-memory-dark.svg">
  <img alt="Idle memory, process tree PSS median, no GPU, Xvfb. Machine A: Tureen 162,073 KiB, Tauri default 276,250 KiB, Tauri default with the no-GPU variables 168,938 KiB. Machine B: Tureen 161,324 KiB, Tauri optimized 273,890 KiB, Tauri optimized with the no-GPU variables 166,594 KiB" src="assets/readme/idle-memory-light.svg" width="760">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/first-paint-dark.svg">
  <img alt="Launch to first contentful paint, median, no GPU, Xvfb. Warm launch: machine A Tureen 103 ms, Tauri default 213 ms, with the variables 127 ms; machine B Tureen 93 ms, Tauri optimized 186 ms, with the variables 107 ms. First launch: machine A Tureen 137 ms, Tauri default 219 ms, with the variables 157 ms; machine B Tureen 122 ms, Tauri optimized 187 ms, with the variables 132 ms" src="assets/readme/first-paint-light.svg" width="760">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/edit-to-package-dark.svg">
  <img alt="Frontend edit to a new package, median: machine A Tureen 84.0 ms, Tauri default 16.6 s; machine B Tureen 80.6 ms, Tauri optimized 27.4 s" src="assets/readme/edit-to-package-light.svg" width="760">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/dev-storage-dark.svg">
  <img alt="Disk used by ten projects including tools: Tureen 7.00 MB, Tauri default 13.05 GB (2026-12-10 run), Tauri optimized 2.16 GB" src="assets/readme/dev-storage-light.svg" width="760">
</picture>

What this shows, and what it does not:

- **Smaller package.** The Tureen deb was 225,168 B against 3,108,582 B
  (Tauri default) and 1,434,604 B (Tauri optimized). Single builds.
- **Less idle memory without a GPU, mostly from one WebKit setting.**
  Tureen's median PSS was 0.59× both Tauri profiles. When no GPU render
  node exists, Tureen turns off WebKit's hardware acceleration. Tauri
  launched with `WEBKIT_DISABLE_DMABUF_RENDERER=1` and
  `WEBKIT_DISABLE_COMPOSITING_MODE=1` (hatched bars, not part of the
  protocol) came within about 4% of Tureen. On machines with a GPU,
  Tureen keeps WebKit's defaults; that case was not measured in this run.
- **Earlier first paint, here.** Tureen's median first paint was shorter
  than every Tauri series, with intervals that exclude zero: 110 ms and
  93 ms on warm launch against the protocol builds, 23 ms and 14 ms
  against the builds with the variables. In the
  [previous run](benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md),
  with WebKit defaults in both, Tureen was **slower**.
- **Edits and disk.** A frontend edit to a new package took 81 to 84 ms
  against 16.6 s and 27.4 s. One project with its tools used 4.13 MB
  against 2.13 GB (Tauri default) and 1.97 GB (Tauri optimized); five
  projects used 5.41 MB against 6.98 GB and 2.06 GB. Ten projects used
  7.00 MB against 2.16 GB for Tauri optimized. Ten Tauri default projects
  did not fit on this run's 16 GB disk; the chart shows the 13.05 GB
  measured for them in the previous run with the same app. The Tauri
  numbers include the Rust toolchain and Cargo caches; this app has no
  `node_modules`.
- **Two of the six [1.0 criteria](specs/product/PRODUCT.md#success-criteria-for-10)
  are met, on Linux only.** None is met on every platform.

### A real app: Pomotroid (partial port)

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/readme/real-app-disk-dark.svg">
  <img alt="Pomotroid, a real Tauri app, project and build output on disk: Tureen 12.97 MB, Tauri default 6.67 GB" src="assets/readme/real-app-disk-light.svg" width="760">
</picture>

One open-source Tauri app, [Pomotroid](https://github.com/Splode/pomotroid),
was ported to Tureen and measured on Linux
([report](benchmarks/results/2026-12-11-real-apps-linux.md)). Building it
with Tauri left a 4.67 GB debug `target/` and a 1.99 GB release
`target/`; the Tureen project, with its outputs, used 12.97 MB and
compiled nothing. A release package took 170 s with Tauri and 5.6 s with
Tureen, including the same SvelteKit build. This is **one app** and a
**partial port**: global shortcuts, the WebSocket server, the updater and
most window controls were dropped, and the Rust backend was rewritten in
TypeScript. Two more Tauri apps, built the same way but not ported,
used 7.13 GB ([Floral Notepaper](https://github.com/Achilng/floral-notepaper))
and 7.26 GB ([CC Switch](https://github.com/farion1231/cc-switch)). By
default each Tauri project keeps its own `target/`, so every app on a
machine adds its own few gigabytes; Tureen apps share one prebuilt runtime.

The charts are drawn from the
[summaries](benchmarks/results/2026-12-11-hello-linux/) of the
2026-12-11 run by [`scripts/charts/readme_charts.py`](scripts/charts/readme_charts.py).
The [Phase 2 IPC report](benchmarks/results/2026-12-10-ipc-phase2.md)
measures Tureen's own bridge; it has no comparator. Results from more
machines, especially with a GPU, are
[welcome](.github/help-wanted/benchmark-machines.md).

## How Tureen compares

No benchmark compares Tureen with Electron, Wails, Neutralinojs, Flutter
or React Native, so this table compares design only, from each project's
own documentation ([sources](specs/research/RESEARCH_SOURCES.md#readme-comparison)).
Details and versions are in the
[competitive analysis](specs/research/COMPETITIVE_ANALYSIS.md).

| | Tureen | Tauri 2 | Electron | Wails 3 | Neutralinojs | Flutter | React Native |
|---|---|---|---|---|---|---|---|
| UI rendered by | System WebView | System WebView | Bundled Chromium | System WebView | System WebView (window mode) | Own engine (Impeller) | Native platform views |
| App logic in | TS/JS; optional sidecar native extensions | Rust, plus your frontend | JS/TS on bundled Node.js | Go | JS; extensions in any language | Dart | JS/TS |
| Native toolchain to build an app | None for conventional apps (Linux verified) | Rust and Cargo, plus a C toolchain per OS: Microsoft C++ Build Tools (Windows), Xcode or its Command Line Tools (macOS), `build-essential` and WebKitGTK headers (Linux) | None; uses prebuilt Electron | Go, plus platform libraries | None; prebuilt binaries | Flutter SDK, plus the Android SDK, Xcode or Visual Studio C++ per target | Android Studio, Xcode; a framework can build for you |
| Bridge in production | Custom scheme and message handlers, no socket | Custom protocol and message handlers, no socket | Chromium IPC | Intercepted `fetch` to a runtime path, no localhost server | Local HTTP and an authenticated WebSocket by default | Not a WebView bridge | Not a WebView bridge |
| Mobile | Android and iOS implemented, **not run on a phone** | iOS and Android | No | Experimental in v3 | No | Yes | Yes, its primary target |
| Desktop | Linux; Windows and macOS on CI runners only | Windows, macOS, Linux | Windows, macOS, Linux | Windows, macOS, Linux | Windows, macOS, Linux | Windows, macOS, Linux | Windows and macOS through Microsoft's out-of-tree projects |
| Maturity | Pre-release, no users | Stable, large ecosystem | Dominant, very large ecosystem | Stable on desktop | Established | Mature, large ecosystem | Mature, large ecosystem |

Where the others are stronger today:

- **Maturity and ecosystem.** All of them ship real apps; Tureen has no
  release. Tauri alone has 30 official plugins and many production apps
  ([feature parity](specs/product/FEATURE_PARITY.md)).
- **Verified platforms.** Tauri, Electron, Flutter and React Native run on
  user devices across their platforms. Tureen has run only on Linux and on
  hosted CI runners.
- **One engine everywhere.** Electron pins Chromium, and Flutter draws its
  own pixels, so a page looks and behaves the same on every OS. Tureen
  inherits each system WebView's differences; on Windows, WebView2 did not
  block `eval` through CSP in our tests, and Tureen adds a script-level
  block that is weaker than engine enforcement
  ([IPC](specs/core/IPC.md)).
- **Startup with a GPU.** With WebKit's default settings in both hosts,
  Tauri reached first paint sooner in the
  [2026-12-10 run](benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md).
  Tureen's lead in the latest run holds only on machines without a GPU.
- **Native power.** Tauri, Wails and Flutter make custom native code a
  first-class path. In Tureen it is an optional sidecar plugin package with
  a lockfile and generated bindings (M1/M2 verified on Linux and Windows,
  macOS unit/staging checks pass; the media benchmark is not done yet), and
  an in-process C ABI for later. It needs a separate native build only when an app actually
  uses native code.

## Platform status

From the [runtime results](runtime/RESULTS.md). **VERIFIED** means a
recorded run with evidence; **hosted runner** means a GitHub Actions
virtual machine, not a desktop or a user device.

| Platform | Status | Verified | Missing |
|---|---|---|---|
| Linux x64 (WebKitGTK) | **VERIFIED** on Debian 13 builders under Xvfb | Runtime, unit, sanitizer and fuzz tests, reference apps, `tureen dev` with live reload, inspector, CLI and MCP agent loop, 14 standard modules, `tureen build`, signed store, deb, rpm, AppImage and tar.gz; release stages also pass on Ubuntu 22.04 | Real desktop sessions (not Xvfb) and more distributions |
| Windows x64 (WebView2) | **VERIFIED on a hosted runner** | Build with MSVC, 20 of 20 unit tests, `hello` and `stream` self-tests (14 and 11 checks); desktop services of the standard modules in a `desktop` self-test (16 of 20 checks pass, 4 skipped); `tureen create`, `tureen dev --detach`, `tureen snapshot`, signed store import and `tureen build --offline` to a zip; cross-builds with clang-cl and mingw-w64 | A real Windows desktop; `tureen dev` with Vite and online runtime downloads (**UNVERIFIED**). **Not implemented:** `process`, the updater, single instance, screenshots, `tureen test`, and nsis or msi on a Windows host |
| macOS (WKWebView) | **VERIFIED on a hosted runner** (Apple silicon) | Build, 29 of 29 unit tests, `hello` and `stream` self-tests; desktop services of the standard modules against the real AppKit objects (11 of 11 cases); `tureen create`, `tureen dev --detach`, `tureen snapshot` | A real Mac, user interaction with the services, `tureen build` on a Mac, a release build and install method. **Not implemented:** the updater and single instance |
| Android | **Partly VERIFIED** | Debug APKs build and pass manifest and signature checks; pairing tested against a JVM receiver on Linux | Install, QR and USB pairing and live reload on a phone |
| iOS | **UNVERIFIED** | Worker contract tests against Apple tool stand-ins on Linux | A Mac with a signing identity and an iPhone |

Still to do: a signed, published release and an independent security
audit. Phase by phase status is in the [roadmap](ROADMAP.md).

## FAQ

**Can I use it in production?**
Not yet. There is no signed release and no security audit, and only Linux
has run end to end. Try it, break it and tell us what you find.

**Why not just use Tauri?**
If you need mobile apps today, a large plugin ecosystem or custom Rust
code, use Tauri. Tureen is for apps that do not need custom native code
and whose authors would rather not install and run a native toolchain or
keep gigabytes of build output per project. The trade-offs are listed in
[feature parity](specs/product/FEATURE_PARITY.md).

**Do I need Rust or a C++ compiler?**
Never Rust. To package an app, no compiler: `tureen build` uses a
prebuilt runtime (verified on Linux). Writing a native extension sidecar
needs a compiler for that sidecar, but conventional apps do not include
one. Today you still compile the CLI and the dev runtime once from source,
because there is no release yet and the first release will not include the
dev runtime.

**Why is the runtime written in C++?**
For small binaries and direct access to each platform's WebView API. Native
extensions use a framed sidecar protocol (and a frozen C ABI remains for
later in-process plugins). The code is built with hardening flags, run
under ASan and UBSan, and fuzzed in CI. The reasoning and the languages
that were prototyped are in [ADR 0004](specs/decisions/0004-runtime-language.md).

**What happens when the WebViews behave differently?**
They do, and Tureen does not hide it. Engine differences are handled with
feature detection, per-platform self-tests and documented findings such
as the WebView2 issues in the [runtime results](runtime/RESULTS.md#windows-native-hosted-runner).
If your app needs one pinned engine, Electron is the better choice.

**Is the benchmark fair to Tauri?**
It follows a [registered protocol](benchmarks/hello/protocol.md),
measures a default and an optimized Tauri setup, and reports where
Tureen loses. The latest run also launches Tauri with the same no-GPU
WebKit setting that Tureen applies, so you can see how much of the gap
comes from that setting. It is one app on Linux machines without a GPU. Reruns on other
hardware are the best way to challenge it.

**Can I migrate an existing app?**
`tureen migrate` converts the parts of a Tauri or Electron project it
understands and lists the rest ([guide](docs/guides/migrating.md)). Rust
commands and Node.js main-process code need to be rewritten.

## Contributing

The most useful help right now is a run on hardware this project does
not have. Each task lists the commands, the evidence to collect and where
to put it:

- [Windows: WebView2 apps on a real Windows host](.github/help-wanted/windows-native.md)
- [macOS: the WKWebView runtime on a real Mac](.github/help-wanted/macos-native.md)
- [Android: install, pair and reload on a phone](.github/help-wanted/android-phone.md)
- [iOS: signed build and install on an iPhone](.github/help-wanted/ios-device.md)
- [Benchmarks against Tauri on more machines](.github/help-wanted/benchmark-machines.md)
- [Independent security audit](.github/help-wanted/external-audit.md)

Report results with the **Platform test result** issue form. Reviews of
the specifications and evidence that refutes a claim are just as welcome.
Read [CONTRIBUTING](CONTRIBUTING.md), [GOVERNANCE](GOVERNANCE.md) and the
[Code of Conduct](CODE_OF_CONDUCT.md); coding agents also read
[AGENTS.md](AGENTS.md). Questions and ideas go to GitHub Discussions.
Report security issues as described in [SECURITY.md](SECURITY.md), not in
public issues.

Documentation: [guides](docs/guides/getting-started.md) ·
[API reference](docs/reference/README.md) ·
[specifications](specs/README.md) ·
[product](specs/product/PRODUCT.md) ·
[architecture](ARCHITECTURE.md) ·
[roadmap](ROADMAP.md) ·
[benchmark methodology](specs/BENCHMARK_METHODOLOGY.md) ·
[decisions](specs/decisions/)

## Acknowledgements

Tureen builds on ideas proven by Tauri, Electron, Capacitor, Expo, Wails,
Neutralinojs, Electrobun, Flutter, React Native, Vite and the MCP
community. Names are used only to refer to those projects.

## License

Licensed under either of

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))
- MIT license ([LICENSE-MIT](LICENSE-MIT))

at your option. The artwork in [`assets/brand/`](assets/brand/README.md) is
licensed under CC BY 4.0; use of the name and logo follows the
[trademark summary](specs/BRANDING.md#trademark-policy-summary).

Unless you explicitly state otherwise, any contribution intentionally
submitted for inclusion in the work by you, as defined in the Apache-2.0
license, shall be dual licensed as above, without any additional terms or
conditions.
