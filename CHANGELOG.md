# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html)
once releases begin.

## [Unreleased]

### Added

- `window.setTheme` changes an existing window's native appearance between
  `system`, `light`, and `dark` after creation; macOS sets `NSWindow.appearance`,
  GTK updates the global dark-theme preference, and Windows returns
  `E_UNSUPPORTED` for explicit light and dark. The Tauri `Window.setTheme` shim
  now forwards to it.
- `window.setMaximized` and `window.toggleMaximize` expose the native
  zoom/maximize state (not fullscreen); `window.getInfo` and `window.list`
  report it as `maximized`.
- The drag-region bridge toggles maximize on a double click over an empty
  titlebar area, matching Tauri's macOS mouseup behavior; a double click that
  turns into a drag cancels the toggle.
- The WKWebView is a child of a plain content view instead of the content
  view itself, matching wry's parent view so native titlebar drags cover the
  whole titlebar strip.
- Phase 0 specifications: product, requirements, architecture, IPC, API
  design, runtime distribution, plugin system, language evaluation, security
  model, development security, live reload, remote development, inspector,
  agent protocol, testing, benchmark methodology, branding and implementation
  plan.
- Research notes: Tauri community analysis, competitive analysis, automation
  landscape, licensing, sources.
- Architecture decision records 0001–0009.
- Repository scaffolding: dual MIT/Apache-2.0 license, contribution guide,
  code of conduct, security policy, governance, issue and PR templates,
  documentation CI.
- Phase 1 experiment plan and Linux prototypes (C, C++, Go, Zig, Rust) with
  measurement scripts and results; C++ hardening follow-up; CLI prototype
  (E9).
- Phase 2 desktop runtime in `runtime/`: hardened C++17 core, PALs for
  WebKitGTK (verified), WebView2 (cross-built) and WKWebView (not built),
  JSON calls, binary calls, pull streams with credit, events with
  coalescing, cancellation and timeouts; `hello`, `stream` and `bench`
  reference apps; unit, property and sanitizer tests; four libFuzzer
  targets; Linux and Windows cross-build CI scripts
  ([results](runtime/RESULTS.md)).
- Phase 2 IPC benchmark on Linux
  ([report](benchmarks/results/2026-12-10-ipc-phase2.md)).
- Phase 2 IPC benchmark on the GitHub-hosted Windows and macOS runners,
  30 runs each, from the opt-in `bench-desktop` workflow, with raw data and
  the binary sizes of the `cl.exe` and macOS release builds
  ([report](benchmarks/results/2026-12-11-ipc-phase2-windows-macos.md)).
- Windows cross-build with clang-cl against the MSVC headers and libraries
  (MSVC ABI, Control Flow Guard), next to mingw-w64.
- Phase 3: operation definitions in `runtime/ops`
  ([ADR 0008](specs/decisions/0008-operation-definitions.md)) and
  `tureen-opgen`, which generates the native tables, the
  [`@tureen/api` SDK](sdk/api/README.md) and the
  [reference docs](docs/reference/README.md); a capability, permission and
  scope engine with explainable denials; `tureen.json` parsing; `app`,
  `window`, `event`, `path` and `os` modules; the `modules` self-test app;
  `tureen permissions list|explain`; property tests and a policy fuzzer.
- Phase 4 local dev loop (Linux): the `tureen` CLI with `create`, `dev`,
  `info`, `doctor`, `logs`, `updates`, `reload`, `snapshot`, `act`,
  `screenshot`, `eval`, `call`, `session` and `mcp serve --stdio`;
  `tureen-dev-runtime` with the dev bridge; live reload levels 1–3 with and
  without Vite; per-session control sockets; `tureen doctor` warnings about
  overlapping grants; CI stage `devloop` with the latency benchmark and the
  scripted agent task through the CLI and MCP
  ([results](runtime/RESULTS.md#phase-4)).
- Phase 5 packaging and distribution (Linux): a BLAKE3 content-addressed
  store with GC and a size budget; runtime downloads over HTTPS or from a
  directory, verified with pinned minisign keys; `tureen.lock`;
  `tureen runtime`, `tureen cache` (alias `store`), `tureen build` and
  `tureen clean`; the generic `tureen-runtime` that loads a `.tpak` asset
  pack; `tureen-release` to lay out an origin; reproducible `.tar.gz`, `.zip`
  and zipped `.app` archives with a signing hook; `frontend.dist` and
  `frontend.buildCommand`; third-party notices in every packaged app; CI
  stage `dist` with tamper checks and the storage benchmark; the `pack`
  fuzzer ([ADR 0009](specs/decisions/0009-runtime-store-and-pack-formats.md),
  [results](runtime/RESULTS.md#phase-5)).
- Phase 6 standard modules (Linux): `fs`, `dialog`, `clipboard`, `shell`,
  `notification`, `menu`, `dragdrop`, `tray`, `process`, `http`, `store`,
  `deeplink` (with single instance), `updater` (minisign and BLAKE3) and
  `log`; session grants from native file dialogs; module settings in
  `tureen.json`; runtime profiles `minimal`, `standard` and `full`; the
  `todo`, `files` and `desktop` reference apps; the `modconfig` fuzzer; a
  [module guide](docs/guides/modules.md)
  ([ADR 0010](specs/decisions/0010-module-settings-and-session-grants.md),
  [results](runtime/RESULTS.md#phase-6)).
- Static documentation site generator with client-side search
  (`scripts/docsite/`).
- Phase 7 mobile and devices: an Android WebView host with a loopback dev
  preview, an iOS WebKit host and a macOS worker build step, paired Linux
  previews over TLS 1.3 with static update fan-out, and remote build
  workers that package content-addressed builds over pinned mutual TLS;
  Android dev enrollment by QR or USB with a Keystore identity and a
  static preview receiver; an iOS worker adapter and device check driver;
  loopback-only workers unless `--allow-non-loopback` is given; listener
  lifecycle checks.
- Phase 8 agents and testing: `tureen test` with WebView test suites,
  failure evidence bundles and hermetic record and replay; a read-only
  local session inspector; MCP tools for dev operations with device locks
  and an audit log; the full agent repair loop through the CLI and MCP,
  checked with the official Python and Go MCP SDKs.
- Phase 9 hardening and supply chain: release verification of distribution
  artifacts, SBOM and provenance outputs, updater rollback gated on the
  first page load, more fuzz targets with a sharded nightly campaign,
  GitHub Actions pinned by commit, dependency review, and the frozen
  plugin C ABI v1 with a baseline test.
- Phase 10 release candidate: `tureen migrate` for Tauri and Electron
  projects, desktop installers (deb, rpm, AppImage, NSIS, MSI), reusable
  Linux Preview runtimes, and a registered Tureen versus Tauri benchmark
  protocol.
- Unsigned release candidate layout (`runtime/ci/release_prepare.py`) with
  a signing rehearsal in CI, an offline signing guide and the external
  audit package checklist.
- CLI installation from the signed release: `install.sh` and `install.ps1`
  that check the minisign signature of `SHA256SUMS`, an npm wrapper for
  `npx tureen`, `.deb` and `.rpm` packages, AUR, Nix, Homebrew, Scoop and
  winget recipes rendered by `packaging/render.py`, and a Linux CI stage
  that tests them against a throwaway-key candidate.
- Phase 6 services in the macOS PAL: dialogs, clipboard, `shell.open`,
  notifications (inside an `.app` bundle), menus with key equivalents,
  status item tray, file drops and `http.fetch` with AppKit, Foundation
  and `NSURLSession`, with a native `test_pal_cocoa` test
  ([results](runtime/RESULTS.md#macos)).
- Phase 6 platform services on Windows (WebView2 PAL): `IFileDialog` and
  `MessageBoxW` dialogs, clipboard text, HTML and PNG, `shell.open` with
  `ShellExecuteExW` (no UNC paths or executable file types), notifications
  as notification-area balloons, menu bar with accelerators and popup
  menus, file drops, tray icon and `http.fetch` over WinHTTP. The `modules`
  unit tests run on Windows, and the `windows` CI job runs the `desktop`
  self-test against the real services
  ([results](runtime/RESULTS.md#windows-native-hosted-runner)).
- CLI output for people and agents: grouped `tureen --help` with examples,
  `tureen help <command>`, `tureen help --json` (command catalog and exit
  codes), "did you mean" for unknown commands and options, `hint`, `docs`
  and `exit` in JSON errors, an error index (`docs/guides/errors.md`),
  `--color auto|always|never` and `--no-color` with `NO_COLOR` and
  `TERM=dumb`, a `tureen doctor` table with WebView, store and device
  checks and a JSON `summary`, build steps and download progress on
  stderr, and a live status view for `tureen dev` on a terminal
  (`--no-status` to turn it off).
- macOS distribution: `tureen build --format dmg` (a UDZO image made with
  `hdiutil`), `--codesign` for nested Mach-O files and nested `.app`/`.xpc`
  bundles before the app with the hardened runtime and without `--deep`, and
  `--notarize` through `notarytool` plus `stapler` for the zipped `.app` and
  the DMG. `runtime/ci/macos.sh`, `release_outputs.sh`, `release_prepare.py`
  and the release workflow collect `macos-arm64` or `macos-x64` artifacts.
  Layout, signing-order and DMG tests run in `ctest`; signing with a real
  Developer ID, notarization and Gatekeeper are **UNVERIFIED** without an
  identity.
- Tauri port support: `tureen migrate --report` (read-only inventory of
  commands, invoke calls, events, plugins, capabilities, imports and native
  Rust, each marked mapped, partial, manual or not implemented, with
  suggested permissions and scopes), `--stubs [--module]` (operation
  definitions, C++ handler skeletons and typed TS wrappers under
  `tureen-port/`, with literal `invoke` calls renamed), more import
  rewrites to `@tureen/api`, and the `tureen-port-from-tauri` agent skill
  in `skills/`.
- Migration bundle and sidecar mappings: `tureen migrate --from tauri`
  copies `bundle.externalBin` (resolving `<name>-<target-triple>` variants
  when the declared path is absent), `bundle.resources`, the first `.icns`
  of `bundle.icon`, `copyright` and `bundle.macOS.minimumSystemVersion` and
  `category` to `tureen.json`, with `partial`/`manual` rows for multi-icon
  arrays, DMG layout and signing settings. `Command::new_sidecar("name")`
  adds a `bundle.externalBin` entry and a `modules.process.commands`
  skeleton with `$EXEDIR` and `PATH` candidates; a static
  `register_uri_scheme_protocol` that reads local files maps to the asset
  protocol, `app.emit` to `event.emit`, and the plugin table reports the
  P4a–P6b implementations instead of "Linux only" and "not implemented"
  claims ([guide](docs/guides/migrating.md#bundled-binaries-and-resources)).
- Windows: `tureen dev`, the agent commands, the store and `tureen build`
  (`.zip`). The dev session listens on a named pipe with a user-only DACL
  instead of a Unix socket, the WebView2 dev runtime connects to it, and
  the store builds with `-DTUREEN_WIN_STORE=ON` (OpenSSL 3 and zlib). A
  desktop smoke test (`runtime/ci/desktop_smoke.py`) runs dev, snapshot,
  session stop, a signed store import, `cache verify` and `tureen build` on
  the hosted Windows runner, and the dev part on the hosted macOS runner.
  Vite, screenshots, state operations and `tureen test` on Windows are not
  covered.
- Linux benchmark of real Tauri v2 apps: a registered protocol, a
  harness in `benchmarks/real-apps/`, a partial Tureen port of Pomotroid,
  and Tauri-only measurements of Floral Notepaper and CC Switch
  ([report](benchmarks/results/2026-12-11-real-apps-linux.md)).
- Protocol rerun of the Linux `hello` comparison against Tauri v2 after
  the no-GPU WebKit change, on machines without a GPU under Xvfb, with
  raw observations. Idle PSS 0.587× Tauri default and 0.589× Tauri
  optimized; shorter first paint than both. A deviation series launches
  Tauri with the same no-GPU WebKit variables: 0.959× and 0.968× PSS.
  Ten Tauri default projects did not fit on the disk
  ([report](benchmarks/results/2026-12-11-tureen-vs-tauri-linux.md)).
- README: a "Coming from Tauri?" section (agent skill, `tureen migrate`
  modes, limits of the automatic port) and a short Pomotroid real-app
  summary.
- Linux start-up development note: on one GPU-less builder, warm first
  paint of `hello` was 128.31 ms for Tureen and 249.78 ms for Tauri 2.13.0
  (medians, n = 30), with a time line of the UI process. Starting the
  navigation before the window is shown was measured and had no effect
  ([development note](benchmarks/results/2026-12-11-linux-startup-dev.md),
  not a protocol run).
- `tureen migrate --from tauri --write` adds `tureen-shim/`: TypeScript
  shims for `@tauri-apps/api/*` and 19 `@tauri-apps/plugin-*` packages,
  resolved by a Vite alias (`withTureenShim`, patched into the Vite config),
  a typed `commands.ts` entry per `#[tauri::command]` (`serde` structs and
  enums included) and `postbuild.mjs`, which moves inline scripts to files
  and copies pages for window routes. Every report row has a file, a line,
  a status and a link to the migration guide; `not-implemented` rows suggest
  an issue. Capabilities keep `deny`, platforms and window globs. New
  `tureen migrate --check` exits 0 when nothing is pending. Coverage on six
  pinned open source apps is measured by
  `benchmarks/real-apps/migrate_coverage.py`
  ([guide](docs/guides/migrating.md#coverage-on-real-apps)).
- `benchmarks/real-apps/migrate-e2e.sh`: migrates pinned real Tauri apps
  with `tureen migrate --write`, builds them, runs them with `tureen dev`
  under Xvfb, clicks through the first page and fails on console errors
  ([guide](docs/guides/migrating.md#end-to-end-on-real-apps)).
- Updater on Windows and macOS: the same slots, trial start and rollback
  as on Linux, `{target}` in `modules.updater.endpoint`, and slot and
  module tests on the hosted Windows and macOS runners
  ([results](runtime/RESULTS.md#updater-on-windows-and-macos)). On
  Windows every slot keeps the WebView2 data folder of the base package.
- `tureen publish`: turns a `tureen build` artifact into a signed update
  (manifest with BLAKE3 hashes, minisign signature checked against the
  app's keys, a directory for any static host), with `--json`; the
  [Ship updates](docs/guides/updates.md) guide; and an end-to-end update
  test (`runtime/ci/update_e2e.py`) on Linux, Windows and macOS.
  minisign 2.0 signatures (`.minisig2`) stop with `E_SIGN_FAILED`.
- ADR 0012 (proposed, pending security review): security patches for the
  shared runtime and the CLI. `tureen build` now notes when `tureen.lock`
  pins a runtime version other than the CLI's (`lock` in `--json`).
- Hidden windows: `tureen.json` windows accept `visible` (default `true`),
  `window.create` accepts `visible`, `window.getInfo` and `window.list`
  report it, and the new `window.show` and `window.hide` operations
  (`window:modify`) show and hide a window without closing it, in the
  GTK, WebView2 and Cocoa PALs. Mobile PALs return `E_UNSUPPORTED`.
  `tureen migrate --from tauri` copies `visible: false` (except on the
  first window) and the window shim calls the new operations, so hiding a
  window keeps its page state; `core:window:allow-show` and `allow-hide`
  map to `window:modify`
  ([guide](docs/guides/migrating.md#hidden-windows)).
- Process command templates: repeated `group` blocks, optional `block`
  blocks with `required` and `exclusive` sets, `stdoutFile` for binary
  output, `term`/`kill` signals, macOS `cwd`, and a small base environment
  ([API design](specs/core/API_DESIGN.md#configuration)).
- Local-file asset protocol: `tureen://app/__tureen/file` serves
  `GET`/`HEAD` with Range, MIME and `fs:read` checks; one response body is
  capped at 16 MiB; `assetUrl` and the Tauri `convertFileSrc` shim use it.
  macOS 27 WKWebView routes `tureen://` media from the Vite dev origin with
  Range; GTK and WebView2 are unverified
  ([API design](specs/core/API_DESIGN.md#asset-protocol),
  [security](specs/security/SECURITY_MODEL.md)).
- Dev asset fallback: when `tureen dev` sets `TUREEN_DEV_URL`,
  `tureen-dev-runtime` starts a token-gated loopback listener for engines
  that do not route `tureen://` media from the dev origin; `assetUrl` uses it
  only after the runtime injects the origin and token. The release runtime
  and `tureen build` output open no listener.
- Bundle staging: `bundle.externalBin`, `resources`, icon, copyright and
  the macOS minimum version/category are staged into the app and Info.plist;
  `$EXEDIR` and `path.executableDir` name the executable directory;
  `tureen doctor` checks bundle paths
  ([configuration](docs/guides/configuration.md),
  [packaging](docs/guides/packaging.md)).
- Program candidates and overrides: a process command's `program` accepts a
  string or an array of up to 16 candidates (`$EXEDIR`, `$RESOURCE`,
  `$APPDATA` or a bare name in `PATH`; the first existing executable wins),
  and a command with `allowOverride` accepts
  `process.setProgramOverride`/`process.clearProgramOverride`
  (`process:configure`). Overrides are app-global in a `0700`/`0600`
  runtime-private file that the page's fs scope cannot read or write, are
  validated as absolute regular executables in the calling window's
  `fs:read` scope, and are audited at `info` level ([API design](specs/core/API_DESIGN.md#configuration),
  [security](specs/security/SECURITY_MODEL.md)).
- Persistent file grants: `dialog.open` and `dialog.save` accept
  `persist: true`, and `dragdrop.enable` accepts
  `grant: "none" | "session" | "persistent"`. Grants are stored
  app-globally by app id and manifest window label in an atomic
  `0700`/`0600` `$APPDATA/.tureen/grants.json`, capped at 1024 entries and
  1 MiB; malformed, oversized, duplicate or unknown-shape files are ignored
  with a log line. They add allow rules only (the window still needs
  `fs:read`/`fs:write`, deny rules win), apply only to manifest windows,
  resolve symlinks at use time, and are listed and revoked with
  `dialog.listGrants`/`dialog.revokeGrant` ([ADR 0013](specs/decisions/0013-persistent-file-grants.md),
  [API design](specs/core/API_DESIGN.md#persistent-grants-p4a),
  [security](specs/security/SECURITY_MODEL.md)).
- Cancellable window close: `window.setCloseGuard` (opt-in, `window:close`,
  window scope), the `window.close-requested` event, `window.cancelClose`,
  and `force` on `window.close`. With a guard on, the native close button,
  Cmd+W, `window.close` and app quit ask the page and keep the window open;
  a second request coalesces and there is no timeout. App quit asks every
  guarded window and is cancelled if one stays open. The close guard is
  wired on macOS (`windowShouldClose:`, `applicationShouldTerminate:`),
  GTK (`delete-event`), Windows (`WM_CLOSE`) and the fake PAL, and the Tauri
  shim maps `onCloseRequested`, with `destroy()` as the forced close
  ([ADR 0016](specs/decisions/0016-cancellable-window-close.md),
  [API design](specs/core/API_DESIGN.md#cancellable-close-p4b),
  [security](specs/security/SECURITY_MODEL.md)). macOS paths are **VERIFIED**
  by unit and native tests; GTK and Windows handlers are **UNVERIFIED** in
  this phase.
- Window chrome and state: `tureen.json` windows and `window.create` accept
  `minWidth`, `minHeight`, `center`, `backgroundColor`, `titleBarStyle`
  (`visible`, `hidden`, `overlay`), `hiddenTitle`, `theme`, `state` and
  `preventOverflow`. macOS maps the full set to AppKit (full-size content
  view, transparent title bar, hidden title, content minimum, background,
  appearance, centering and an on-screen clamp); GTK and Windows map minimum
  size, background, centering, position and maximize and return
  `E_UNSUPPORTED` for the title-bar styles and non-system themes (GTK
  approximates a theme with the global dark preference). With `state: true`
  the runtime stores `x`, `y`, `width`, `height` and `maximized` per label in
  `$APPDATA/window-state.json` plus `visible`, `fullscreen` and
  `decorations` when the platform reports them, restores before the first
  show, clamps off-screen geometry to the nearest screen and saves after a
  debounced move/resize, on close and on quit. The file is page-writable and
  every field is validated. `tureen migrate --from tauri` copies the new
  options and maps `titleBarStyle: "transparent"` to `hidden`
  ([API design](specs/core/API_DESIGN.md#window-chrome-and-state-p5a),
  [configuration](docs/guides/configuration.md),
  [migrating](docs/guides/migrating.md#window-chrome)). macOS is
  **VERIFIED** by native and unit tests; GTK and Windows are **UNVERIFIED**
  in this phase.
- Custom titlebar dragging: `window.startDragging` (`window:modify`, window
  scope, target defaults to the calling window) and a page-bridge binding for
  `[data-tauri-drag-region]` that starts a native move on the primary button
  and leaves buttons and interactive children alone. macOS uses
  `performWindowDragWithEvent:` with the current mouse-down and returns
  `E_UNSUPPORTED` outside one; GTK uses `gtk_window_begin_move_drag` while
  the primary button is held; Windows uses `ReleaseCapture` plus
  `WM_NCLBUTTONDOWN`; Android and iOS return `E_UNSUPPORTED`. WKWebView
  reports no `-webkit-app-region` support, so the data attribute is the
  supported path. The Tauri shim maps `Window.startDragging()`
  ([API design](specs/core/API_DESIGN.md#window-dragging-p5b),
  [migrating](docs/guides/migrating.md#custom-title-bars-and-dragging)).
  The macOS error path and the missing CSS support are **VERIFIED**; the
  native drag gesture and the GTK and Windows paths are **UNVERIFIED** in
  this phase.
- Menu roles and mutation: menu items (window, context and tray menus) accept
  `role` (`about`, `services`, `hide`, `hideOthers`, `showAll`, `quit`, `close`, `minimize`, `zoom`,
  `fullscreen`, `undo`, `redo`, `cut`, `copy`, `paste`, `selectAll` and the
  top-level `app` role). macOS maps each role to its AppKit selector and key
  equivalent, and `quit`/`close` use the P4b gate; the `app` role merges
  custom items with the standard application menu. `menu.setItem` updates a
  label, enabled or checked state, or accelerator; `menu.setSubmenuItems`
  replaces one submenu (Open Recent) with the same 4-level and 512-item
  caps. The runtime keeps the parsed tree per window and rebuilds through
  the PAL. Custom ids keep `menu.click`; role items emit no click. The Tauri
  shim maps `PredefinedMenuItem` to roles, sends `setAsAppMenu` as an `app`
  role menu, and routes item and container changes to the mutation
  operations ([API design](specs/core/API_DESIGN.md#menus-p6a),
  [migrating](docs/guides/migrating.md#menus-roles-and-open-recent)).
  macOS role dispatch and dynamic menus are **VERIFIED** by native and unit
  tests; GTK and Windows role dispatch is **UNVERIFIED** in this phase.
- Drag phases, system accent, open/reveal and Tauri detection: with
  `dragdrop.enable`, a file drag emits `dragdrop.enter`, `dragdrop.over` and
  `dragdrop.leave` around `dragdrop.drop`, with scoped paths, an optional
  physical `position` and the existing `denied` count on drop; only a drop
  can add a grant. macOS uses `NSDraggingDestination`, GTK the first
  `drag-motion` as enter, and Windows the WebView2 DOM drag events. The
  Tauri shim maps the four events to `Window.onDragDropEvent`. `os.accentColor`
  returns the macOS control accent as `#RRGGBB` (null on Linux and when
  Windows reports no DWM value). `shell.open` accepts exactly one of `url` or
  `path`, and `shell.reveal` shows a path in the file manager; both require an
  existing resolved path in `fs:read` and refuse programs. The page bridge
  defines a minimal `window.__TAURI_INTERNALS__` (labels, `transformCallback`,
  a rejecting `invoke`) and never `window.__TAURI__`
  ([API design](specs/core/API_DESIGN.md#drag-events-accent-openreveal-and-tauri-detection-p6b),
  [security](specs/security/SECURITY_MODEL.md#paths)).
  macOS drag phases, accent, path opening/reveal and the detection shape are
  **VERIFIED**; GTK and Windows drag phases, accent and open/reveal are
  **UNVERIFIED** (not built or run on those platforms in this phase).
- Custom title-bar parity (P5c): `tureen.json` `windows[]` and
  `window.create` accept `trafficLightPosition` (`{ "x", "y" }`, integers
  0–1024). macOS insets the three standard window buttons like tao's
  `inset_traffic_lights` and re-applies the inset after a title change, a
  resize and after leaving native fullscreen; GTK and Windows ignore the
  field.
  `window.getInfo` and `window.list` report `fullscreen`, populated from the
  PAL, and the Tauri shim's `Window.isFullscreen()` reads it instead of
  `document.fullscreenElement`. The Tauri shim's `dialog.open`/`save` accept
  the Tureen `persist` extension, `dragdrop.enable` without `grant` keeps the
  mode already set (so `onDragDropEvent` does not reset a persistent grant),
  and the drag-region bridge honors `data-tauri-drag-region="false"` and
  cancels the default mousedown action like Tauri's drag.js.
  `tureen migrate --from tauri` copies `trafficLightPosition`
  ([API design](specs/core/API_DESIGN.md#window-chrome-and-state-p5a),
  [configuration](docs/guides/configuration.md)). macOS is **VERIFIED** by
  the native and unit tests; GTK and Windows are **UNVERIFIED** (not built or
  run on those platforms in this change).

- C++ safety profile, stage 1
  ([ADR 0018](specs/decisions/0018-layered-cpp-memory-safety.md),
  [profile](specs/security/CPP_SAFETY_PROFILE.md)): Layer 0 build flags
  from one list (`runtime/cmake/hardening.flags`) shared by CMake and the
  iOS build script, each applied only when the compiler accepts it, with
  library hardening chosen by standard library and verifiers for compile
  commands and ELF files; report-only Layer 1 warnings (`TUREEN_SAFETY_REPORT`)
  and a clang-tidy profile; header-only helpers in `runtime/src/safety/`
  (unsafe marker, annotated mutex, checked spans, generation-checked
  handles, owner and borrow wrappers) with unit tests, not yet used by the
  runtime; the marker check script and budget; a ThreadSanitizer option
  (`TUREEN_TSAN`); non-blocking `safety-report` and `tsan` CI jobs. All 39
  tests pass on Linux in release, ASan and UBSan, and ThreadSanitizer
  builds; other platforms are **UNVERIFIED**
  ([results](runtime/RESULTS.md#c-safety-profile-stage-1)).

### Changed

- Linux PAL: without a usable GPU render node, WebKitGTK runs without
  accelerated compositing (and, on X11, without the DMA-BUF renderer), and
  the UI process trims its free heap after each page load. Idle `hello`
  PSS on a GPU-less builder: 267,209.5 → 164,270 KiB; warm first paint
  169.1 → 92.9 ms ([development note](benchmarks/results/2026-12-11-linux-idle-memory-dev.md),
  not a protocol run).
- README rewritten as a project landing page: quick start, architecture
  diagram, verified highlights, the Tureen versus Tauri Linux results with
  their caveats, a design comparison with Tauri, Electron, Wails,
  Neutralinojs, Flutter and React Native, platform status that matches
  the [runtime results](runtime/RESULTS.md) and a FAQ. Benchmark charts in
  `assets/readme/` are drawn from the recorded summaries by
  `scripts/charts/readme_charts.py` (standard library only).
- README benchmark figures and charts now come from the 2026-12-11 Linux
  rerun and show the Tauri series with the no-GPU variables as hatched
  bars. The platform table lists the Windows `tureen dev`, `tureen build`
  and desktop services, and the macOS desktop services, verified on hosted
  runners.
- New logo. The mark, favicon, app icons for Windows, macOS and Linux and
  the social preview are built from one master image by
  `scripts/brand/build_icons.py`; the README and the documentation site
  use them.
- `tureen permissions` exits with 3, not 2, for configuration errors, as
  the [exit codes](specs/product/DEVELOPER_EXPERIENCE.md#exit-codes) require.
- Exit code 9 also covers a required artifact that is unavailable, such as
  a runtime missing from the store with `--offline`.
- Runtime and CLI version 0.6.0.
- Runtime language: hardened C++ core with C ABI boundaries
  ([ADR 0004](specs/decisions/0004-runtime-language.md), accepted
  2026-12-09).
- CLI language: hardened C++ with OpenSSL, linked statically
  ([ADR 0005](specs/decisions/0005-cli-language.md), accepted 2026-12-10,
  from experiment E9).
- Module selection: prebuilt profiles for built-in modules, verified shared
  libraries for third-party plugins, no link kit in 0.x
  ([ADR 0007](specs/decisions/0007-module-selection.md)).
- Device channel: TLS 1.3 with mutual authentication and pinned keys; QR and
  USB pairing; code pairing deferred until a maintained standard PAKE exists
  ([ADR 0006](specs/decisions/0006-pairing-channel.md)).
- Target matrix: Linux minimum raised to glibc 2.35 (Ubuntu 22.04,
  Debian 12) after checking WebKitGTK packages; Windows uses the MSVC ABI
  with `clang-cl`.

### Fixed

- Local-file assets: rangeless requests for files over 16 MiB now return
  `200` with `Accept-Ranges: bytes` and the full `Content-Length` instead of
  `416`, and large bodies are streamed from the file in bounded chunks. This
  fixes WebKitGTK media playback, whose loader starts with a rangeless GET;
  `206` range responses are also streamed whole instead of being shortened to
  16 MiB.
- macOS: `trafficLightPosition` now leaves the buttons at their native y in
  the taller title-bar container, so their visible offset grows with `y` and
  matches Tauri's result for the same value (they were previously kept at the
  native absolute offset and sat too high for a 52 px custom titlebar).
- macOS: `preventOverflow` keeps at least an 80 by 28 point titlebar strip
  reachable instead of forcing the whole frame inside the visible screen. A
  window as large as the screen no longer snaps back to a fixed origin after
  a titlebar drag.
- macOS: `window.startDragging` now synthesizes the mouse-down AppKit expects
  when the asynchronous call arrives after the event queue moved on, while a
  mouse button is held. Click-and-hold titlebar drags no longer depend on the
  IPC racing the original event; without a held button it still returns
  `E_UNSUPPORTED`.
- macOS: opening or showing a window activates the app, so the first menu-bar
  click opens the menu instead of only activating an inactive dev app.

- `dialog.save` now grants `fs:read` as well as `fs:write` for every picked
  path, for session grants and `persist: true` grants, without duplicating a
  grant for the same path and kind. A saved file can therefore be read back
  with `fs`, opened or revealed with `shell.open`/`shell.reveal`, and served
  by the asset route. `dialog.listGrants` reports the two entries; the
  dialog summaries, the migration guide and the security model document it
  ([API design](specs/core/API_DESIGN.md#persistent-grants-p4a),
  [security](specs/security/SECURITY_MODEL.md)).
- `tureen migrate --from tauri` reads `src-tauri/tauri.sidecar.conf.json`
  and merges its bundle fields, so a target app that keeps
  `bundle.externalBin` in the sidecar config gets `bundle.externalBin` in
  `tureen.json`. It also declares `modules.process.commands` for every
  externalBin basename (after the target-triple suffix) and every literal
  `resolve_tool("ENV", "name")` in `src-tauri/src/binaries.rs`, with the
  staged `$EXEDIR` basenames, fixed candidates, a PATH fallback and
  `allowOverride: true`; a missing file is reported as `manual` instead of
  inventing a command. Capitalized Tauri `titleBarStyle` and `theme` values
  are lowercased before mapping, and a detected
  `tauri-plugin-window-state` sets `"state": true` on the migrated windows
  ([guide](docs/guides/migrating.md#bundled-binaries-and-resources)).
- `window.create` in `tureen dev` with a dev server loads its page from
  the dev server origin, like the windows of `tureen.json`, instead of
  `tureen://app`, where the page was "not found". Packaged apps open every
  window of `tureen.json`, not only the first one.
- `tureen migrate --from tauri`: windows with `visible: false` no longer
  show at start (see Hidden windows above). Windows-only steps of `beforeBuildCommand`, such as `taskkill`,
  are dropped from `frontend.buildCommand`. Command types declared in
  two modules resolve by module path, `chrono` dates are strings, and the
  "command not ported" error links to the commands section of the guide.
- `tureen migrate --from tauri` maps `deny-*` permissions to `deny`
  instead of granting them, and reports an unreadable source file as a
  `manual` row instead of stopping.
- `tureen migrate --from tauri` no longer fails with `E_MIGRATE` on a
  window with an empty title, a size outside 100-16384 or an invalid label;
  it skips the value and records a finding.
- The `bench` app measures memory on Windows (working set) and macOS
  (resident size), and its event fan-out keeps 1000 events/s when the
  platform timer is coarser than 1 ms.
- Windows and macOS: `hello` and `stream` pass on GitHub-hosted runners.
  The WebView2 PAL no longer sends COOP and COEP, which removed the bridge,
  and adds the CSP as a `<meta>` element with a script that blocks `eval`
  and the `Function` constructors. On macOS the CLI finds its own path,
  pipe writes no longer raise `SIGPIPE`, and Linux-only modules are skipped
  in the tests.
- Windows: `fs.copyFile` onto the same file no longer truncates it, and a
  recursive `fs.mkdir` no longer creates folders above the highest folder
  with `fs:write`.
- A race in the updater test between the staging cleanup and the next
  update.
- The MCP SDK checks in CI use the official Python SDK 2.3.0 and Go SDK
  1.9.1, which fix security advisories in the test-only dependencies,
  and accept the 2026-07-28 protocol revision that the Go SDK negotiates.
- Pairing and worker TLS code build against OpenSSL 4.0 without deprecated
  calls; the AUR source package now builds on Arch Linux.
- Linux release binaries are built on Ubuntu 22.04 and checked against the
  glibc 2.35 floor; CI tooling works with the Ubuntu 22.04 packages.
