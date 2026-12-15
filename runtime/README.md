# Tureen runtime

The desktop runtime core (Phase 2 of the
[implementation plan](../specs/IMPLEMENTATION_PLAN.md#phase-2--desktop-runtime-core))
with the operation registry, policy engine and core modules of Phase 3, the
dev runtime of Phase 4, the generic release runtime of Phase 5 and the
standard and optional modules of Phase 6.
Hardened C++17 per [ADR 0004](../specs/decisions/0004-runtime-language.md).

| Path | Contents |
|---|---|
| `include/tureen/pal.h` | Platform abstraction layer: internal C ABI |
| `include/tureen/pal_modules.h` | PAL services for the Phase 6 modules: dialogs, clipboard, URLs, notifications, menus, drops, tray, HTTP, single instance |
| `include/tureen/pal_surface.h` | Internal PAL interface for native surface presentation (ADR 0017); macOS/Linux/Windows report unavailable pending gates, fake PAL presents in tests |
| `src/core/` | JSON parser, IPC envelope, calls, cancellation, timeouts, streams, events, asset serving; operation specs and validator (`ops`), capability engine (`policy`), `tureen.json` parser (`manifest`), app directories, `.tpak` asset packs (`pack`), native surface manager (`surface`) |
| `ops/` | Operation definitions ([ADR 0008](../specs/decisions/0008-operation-definitions.md)) |
| `tools/opgen.cpp` | `tureen-opgen`: generates `src/generated/ops.cpp`, the [TypeScript SDK](../sdk/api/README.md) and the [reference docs](../docs/reference/README.md) |
| `src/generated/` | Generated operation tables. Do not edit; run the `generate` target |
| `src/modules/` | Core modules (`app`, `window`, `event`, `path`, `os`) in `tureen_modules`; the Phase 6 modules in `tureen_std_modules` (`fs`, `store`, `log`, `process`, `dialog`, `clipboard`, `shell`, `notification`, `menu`, `dragdrop`, `tray`, `http`, `deeplink`, `updater`, experimental `surface`) |
| `src/js/bridge.js` | Page bridge injected at document start: `window.__tureen` |
| `src/js/dev_bridge.js` | Dev bridge, only in `tureen-dev-runtime`: console capture, snapshots, actions, stylesheet swaps, Vite HMR results |
| `apps/devruntime/` | `tureen-dev-runtime`: loads a project from disk or a loopback dev server for `tureen dev`; dev-only surface test producer (`TUREEN_DEV_SURFACE_TEST`) and surface metadata/incomplete screenshot contract |
| `apps/runtime/` | `tureen-runtime`: the generic release runtime; loads `<name>.tpak` next to itself ([ADR 0009](../specs/decisions/0009-runtime-store-and-pack-formats.md)) |
| `cmake/deps.cmake` | zstd and BLAKE3, fetched with pinned hashes ([notices](../THIRD_PARTY_NOTICES.md)) |
| `src/pal/linux/` | GTK 3 + WebKitGTK 2.40+ (`webkit2gtk-4.1`); the module services use GTK, GIO D-Bus and libsoup 3 |
| `src/pal/windows/` | Win32 + WebView2 (module services: `E_UNSUPPORTED`) |
| `src/pal/macos/` | AppKit + WKWebView (module services: `E_UNSUPPORTED`) |
| `apps/` | `hello`, `stream` and `bench` reference apps; `modules` self-test of the core modules and policy; `todo`, `files` and `desktop` for the Phase 6 modules ([guide](../docs/guides/modules.md)) |
| `tests/` | Unit and property tests against a deterministic fake PAL |
| `fuzz/` | libFuzzer targets: JSON, paths and URLs, envelopes, scheme requests, policy inputs, asset packs, module settings |
| `../cli/` | `tureen` CLI: `permissions` (Phase 3); `create`, `dev`, `info`, `doctor`, the agent commands and `mcp serve` (Phase 4); `runtime`, `cache`, `build`, `clean` and `tureen-release` (Phase 5) |
| `ci/` | Build scripts for Linux and for the Windows cross-build; `devloop_bench.py` and `agent_task.py` for the Phase 4 checks; `dist_check.py` and `storage_bench.py` for Phase 5; `gui_session.py` (test D-Bus desktop services and a key driver) for Phase 6 |

## Platform status

| Platform | Build | Unit tests | Reference apps |
|---|---|---|---|
| Linux (WebKitGTK) | **VERIFIED** (GCC 14, Clang 19) | **VERIFIED**, also under ASan + UBSan | **VERIFIED** under Xvfb |
| Windows (WebView2) | **VERIFIED** with clang-cl (MSVC ABI) and mingw-w64, cross-compiled | **VERIFIED** under Wine | **UNVERIFIED**: needs a Windows host |
| macOS (WKWebView) | **UNVERIFIED**: needs a Mac | **UNVERIFIED** | **UNVERIFIED** |

Evidence: [RESULTS](RESULTS.md). The CI workflow
(`.github/workflows/runtime.yml`) has native Windows and macOS jobs; they
have not run yet because the repository is not published.

## Build

Linux (Debian 13 or Ubuntu 24.04):

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config libwebkit2gtk-4.1-dev \
  libsoup-3.0-dev libssl-dev zlib1g-dev
cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
TUREEN_SELFTEST=1 ./build/tureen-hello   # exits 0 when every check passes
```

Options: `-DTUREEN_SANITIZE=ON` (ASan + UBSan), `-DTUREEN_FUZZ=ON` (Clang,
libFuzzer), `-DTUREEN_PAL=none` (core and tests only),
`-DTUREEN_TRUSTED_KEYS=<minisign public key>` (lets the CLI verify runtime
downloads; without it, downloads are refused),
`-DTUREEN_RUNTIME_PROFILE=minimal|standard|full` (modules in
`tureen-runtime`; default `minimal`,
[ADR 0010](../specs/decisions/0010-module-settings-and-session-grants.md)),
`-DTUREEN_UPDATER=OFF` (no updater module; otherwise it needs OpenSSL 3). The configure step downloads
zstd and BLAKE3; offline builds pass `-DFETCHCONTENT_SOURCE_DIR_ZSTD=<dir>`
and `-DFETCHCONTENT_SOURCE_DIR_BLAKE3=<dir>`.
`runtime/ci/linux.sh` runs everything CI runs.

Windows: `runtime/ci/windows-cross.sh` cross-compiles with clang-cl against
the MSVC headers and libraries, and with mingw-w64. On a Windows host, use
MSVC with the WebView2 SDK: see the `windows` job in the workflow.

After changing `ops/*.json`, regenerate and commit the output:

```sh
cmake --build build --target generate
```

## Dev loop

```sh
build/tureen create my-app            # or --template vite, then npm install
cd my-app
../build/tureen dev                   # window with live reload; Ctrl-C stops it
```

`tureen dev --detach` runs the session in the background. Then
`tureen snapshot`, `tureen act click e3`, `tureen logs --level error`,
`tureen updates` and `tureen session stop` work from the project directory,
and `tureen mcp serve --stdio` exposes the same operations to MCP clients.
`tureen dev` looks for `tureen-dev-runtime` in `TUREEN_DEV_RUNTIME`, next
to itself, in the store or on `PATH`. Linux only for now
([status](../specs/product/DEVELOPER_EXPERIENCE.md#implementation-status-phase-4)).

## Packaging

```sh
tureen runtime fetch --origin <https URL or directory>   # verified download into the store
tureen build                                             # release/<app>-<version>-linux-x64.tar.gz
tureen cache status                                      # store size; `tureen cache gc` cleans it
```

`tureen build` runs `frontend.buildCommand`, packs `frontend.dist`, adds the
runtime from the store and writes a reproducible archive. No release origin
is configured yet, so `--origin` (or `TUREEN_RELEASE_ORIGIN`) is required
([status](../specs/core/RUNTIME_DISTRIBUTION.md#implementation-status-phase-5)).

## Permissions

Operations defined in `ops/` need a permission granted by a capability in the
app's `tureen.json` ([security model](../specs/security/SECURITY_MODEL.md#phase-3-implementation)).
Commands an app registers itself need none. To see why a call is allowed or
denied without running the app:

```sh
tureen permissions explain window.setTitle --config tureen.json --window main --args '{"title":"x"}'
```

Set `TUREEN_DEV=1` to put the full decision trace into permission errors.

## Page API

```js
const T = window.__tureen;
await T.invoke("hello.greet", { name: "Ada" });                 // JSON call
await T.invoke("op.name", args, { signal, timeoutMs });         // cancel or bound it
const bytes = await T.invoke("op.name", {}, { body, binary: true }); // byte channel
const off = T.on("event-name", (payload) => {});                // native → page events
await T.emit("event-name", payload);                            // page → native events
const stream = T.stream(id);                                    // ReadableStream<Uint8Array>
```

Errors reject with `TureenError` carrying a stable `code`
([IPC](../specs/core/IPC.md#message-model)).

## Native API

```cpp
tureen::Runtime rt;
rt.register_op("hello.greet", {}, [](tureen::Request &r) {
  r.responder.respond(tureen::Result::ok(r.args));
});
rt.init();
rt.open_window({});
return rt.run();
```

Handlers run on the main thread unless registered with `blocking = true`,
which moves them to a bounded pool. `Responder::respond` is thread-safe and
answers at most once; late answers after a timeout, cancellation, reload or
window close are dropped and counted.
