# Target Matrix

Status: **Draft**, updated after Phase 1 (2026-12-10). The Linux minimum and
the Windows ABI are decided from Phase 1 evidence. Other minimum versions are
still proposals until real-device testing (Phase 5 and Phase 7 in the
[IMPLEMENTATION_PLAN](../IMPLEMENTATION_PLAN.md)).

## Target names

Format: `<os>-<arch>[-<variant>]`. Used in `tureen.json`, CLI flags, store
paths and release artifacts.

| Tureen target | LLVM triple | WebView | Min OS (proposed) | Pri |
|---|---|---|---|---|
| `macos-arm64` | `aarch64-apple-macos` | WKWebView | macOS 13 | P0 |
| `macos-x64` | `x86_64-apple-macos` | WKWebView | macOS 13 | P1 |
| `windows-x64` | `x86_64-pc-windows-msvc` | WebView2 (Evergreen) | Windows 10 21H2 | P0 |
| `windows-arm64` | `aarch64-pc-windows-msvc` | WebView2 | Windows 11 | P1 |
| `linux-x64` | `x86_64-linux-gnu` | WebKitGTK 4.1 / 6.0 | glibc 2.35 (Ubuntu 22.04, Debian 12) | P0 |
| `linux-arm64` | `aarch64-linux-gnu` | WebKitGTK 4.1 / 6.0 | glibc 2.35 (Ubuntu 22.04, Debian 12) | P1 |
| `android-arm64` | `aarch64-linux-android` | Android System WebView | Android 8 (API 26) | P1 |
| `android-x64` | `x86_64-linux-android` | Android System WebView | API 26 (emulator) | P1 |
| `ios-arm64` | `aarch64-apple-ios` | WKWebView | iOS 16 | P1 |
| `ios-sim-arm64` | `aarch64-apple-ios-simulator` | WKWebView | iOS 16 | P1 |

- **Windows ABI: MSVC**, built with `clang-cl` and the MSVC STL
  ([ADR 0004](../decisions/0004-runtime-language.md)). `clang-cl` stopped more
  of the hardening test bugs than `cl` or mingw-w64 GCC
  ([hardening results](../../experiments/phase1/hardening/RESULTS.md#windows-msvc-abi-under-wine-2026-12-09)).
  The Phase 2 runtime, its WebView2 PAL and its apps cross-build with
  `clang-cl` and pass their unit tests under Wine
  ([runtime results](../../runtime/RESULTS.md#windows-ciwindows-crosssh)).
  These runs used Wine. On a GitHub-hosted Windows Server 2022 runner the
  runtime builds with `cl.exe` and `hello` and `stream` pass with WebView2
  ([results](../../runtime/RESULTS.md#windows-native-hosted-runner)); the
  `clang-cl` build has not run on Windows (**UNVERIFIED**).
- **Linux minimum: glibc 2.35.** Older releases that are still common
  (Ubuntu 20.04 with glibc 2.31, Debian 11) do not ship
  `libwebkit2gtk-4.1-0`, so the runtime cannot run there anyway. Release
  runtimes are built against the oldest supported glibc (see the
  [WebKitGTK matrix](#linux-webkitgtk-matrix)).
- Universal macOS binaries are produced by merging both architectures.
- **Local dev loop** (Phase 4): `tureen dev`, the dev runtime and the agent
  commands run on Linux (**VERIFIED** under Xvfb with WebKitGTK 2.54.3,
  [results](../../runtime/RESULTS.md#phase-4)). The CLI builds and its unit tests
  pass on a GitHub-hosted macOS 15 runner, where `tureen dev --detach`,
  `tureen snapshot` and `tureen session stop` also pass
  ([results](../../runtime/RESULTS.md#macos)). On Windows `tureen dev` uses a
  user-only named pipe and the WebView2 dev runtime; the same smoke test
  passes on a GitHub-hosted Windows Server 2022 runner
  ([results](../../runtime/RESULTS.md#windows-dev-loop)). Vite on Windows is
  **UNVERIFIED**; screenshots, state operations, `tureen test` and source
  edits are **not implemented** there. Neither has run on a user desktop.
- **Packaging and store** (Phase 5): `tureen build`, the store and signed
  runtime downloads run on Linux (**VERIFIED**,
  [results](../../runtime/RESULTS.md#phase-5)). `tureen build` also writes
  Windows `.zip` and macOS `.app` layouts from Linux, which have not run on
  those systems (**UNVERIFIED**). On Windows, the store, `cache import`,
  `cache verify` and `tureen build` (`.zip`) pass on a hosted runner with a
  CLI built with `-DTUREEN_WIN_STORE=ON`
  ([results](../../runtime/RESULTS.md#windows-dev-loop)); a CLI built
  without OpenSSL and zlib returns `E_UNSUPPORTED` for them. The `nsis` and
  `msi` formats on a Windows host are **not implemented**.
- **Standard modules** (Phase 6): every module works on Linux with GTK 3,
  WebKitGTK, libsoup 3 and D-Bus services (notifications and
  StatusNotifierItem trays) (**VERIFIED** under Xvfb with test D-Bus
  services, [results](../../runtime/RESULTS.md#phase-6)). Real drag and drop
  through XDND and real desktop notification servers and tray hosts have
  not been exercised (**UNVERIFIED**). On macOS the Cocoa PAL implements
  dialogs, clipboard, `shell.open`, notifications, menus, tray, file drops
  and `http.fetch` with AppKit and Foundation (**VERIFIED** on a hosted
  runner, [results](../../runtime/RESULTS.md#macos)); notifications need
  an `.app` bundle, and use by a person (keyboard, Finder drops, panel
  choices, notification clicks) is **UNVERIFIED**; single-instance
  forwarding is **not implemented**. The updater passes its slot and
  module tests on a hosted runner (**VERIFIED** on a hosted runner, not on
  a Mac of ours); it breaks the bundle's code signature (**UNVERIFIED**
  with Gatekeeper). On Windows the
  WebView2 platform layer implements dialogs, clipboard, `shell.open`,
  notifications (notification-area balloons), menus with accelerators,
  drag and drop, tray and `http.fetch` (WinHTTP); the `modules` unit tests
  and the `desktop` self-test pass on a GitHub-hosted Windows Server 2022
  runner (**VERIFIED** on a hosted runner,
  [results](../../runtime/RESULTS.md#windows-native-hosted-runner)). A real
  file drop, opening a URL in a browser and how the balloon looks on
  screen have not been exercised (**UNVERIFIED**). The updater passes its
  slot and module tests on the hosted runner when the runtime is built
  with OpenSSL (**VERIFIED** on a hosted runner, not on real hardware).
  `process` and single instance are **not implemented** on Windows. `fs`, `store`,
  `log` and `deeplink` are portable code and pass the `modules` unit tests
  on both hosted runners.

## What each host can do

"Package" means producing an installable artifact from prebuilt runtimes;
"Sign" means signing that satisfies the platform's distribution rules.

| Target ↓ / Host → | Linux | macOS | Windows |
|---|---|---|---|
| macOS: package | Yes (zipped `.app`; `.dmg` needs `hdiutil` on a macOS host) | Yes (zipped `.app`, `.dmg`) | Yes (zipped `.app`; unsigned) |
| macOS: sign + notarize | No (`--codesign`/`--notarize` need a macOS host; third-party signers are not integrated) | Yes with a Developer ID and a notary keychain profile; the tool contract is VERIFIED, real credentials **UNVERIFIED** | No |
| macOS: run | No | Yes | No |
| Windows: package | Yes (`.zip`, NSIS-style `.exe`; `.msi` tooling to confirm) | Yes | Yes |
| Windows: sign | Yes with osslsigncode-style tools (REPORTED) + cloud HSM | Same | Yes |
| Windows: run | No (Wine not a supported target) | No | Yes |
| Linux: package | Yes | Yes | Yes |
| Linux: run | Yes | No (VM) | WSL2 + WSLg (REPORTED) |
| Android: package APK/AAB | Yes (requires signing tools; no NDK for conventional apps) | Yes | Yes |
| Android: install + run on device | Yes (adb) | Yes | Yes |
| iOS: package + sign | **No** (Apple tooling is macOS only) → macOS worker | Yes | No → macOS worker |
| iOS: install on device | USB from Linux documented by pymobiledevice3 and ideviceinstaller (REPORTED, not tested on a device); wireless: no evidence | Yes | Partial (REPORTED) |

Native plugins are prebuilt shared libraries per target
([ADR 0007](../decisions/0007-module-selection.md)), so apps that only use
published plugins need no compiler. Plugin authors need a C/C++ toolchain
per target: Clang cross-compiles for Linux and Windows (MSVC ABI with the
Windows SDK); Apple and Android targets need the vendor SDKs, in practice on
vendor hosts or workers
([REMOTE_DEVELOPMENT](../devloop/REMOTE_DEVELOPMENT.md#build-workers)).

iOS device install from Linux: pymobiledevice3 (GPL-3.0) documents Linux
support, app install and iOS 17+ tunnels without root; ideviceinstaller
(libimobiledevice) documents app install. Neither was tested with a device
in Phase 1. Tureen would call such a tool as a separate program, not link
it (licence boundary; see
[LICENSING](../research/LICENSING.md#3-reuse-constraints-for-a-permissive-project)).

## Linux WebKitGTK matrix

Package data checked on 2026-12-10 (VERIFIED from the Launchpad, Debian
madison and Fedora mdapi package indexes; current versions include
updates):

| Distribution | glibc | WebKitGTK (current) | `4.1` (GTK 3) | `6.0` (GTK 4) | Tureen |
|---|---|---|---|---|---|
| Ubuntu 20.04 | 2.31 | n.a. | No | No | Not supported |
| Debian 11 | 2.31 | n.a. | No | No | Not supported |
| Ubuntu 22.04 | 2.35 | 2.50.4 | Yes | Yes | Minimum |
| Debian 12 | 2.36 | 2.50.6 | Yes | Yes | Supported |
| Ubuntu 24.04 | 2.39 | 2.52.6 | Yes | Yes | Supported |
| Debian 13 | 2.41 | 2.52.6 (2.54.3 security) | Yes | Yes | Supported |
| Fedora 44 | n.c. | 2.54.3 | Yes | Yes | Supported |

- `webkit2gtk-4.1` (GTK 3) is the default runtime for the MVP;
  `webkitgtk-6.0` (GTK 4) is a second runtime variant.
- `webkit2gtk-4.0` (libsoup2) is not supported.
- n.a.: the 4.1 and 6.0 packages are absent. n.c.: not checked.

- WebKitGTK is LGPL-2.1: linked dynamically from the system, never bundled in
  `.deb`/`.rpm`. AppImage and Flatpak packaging must document the obligations
  ([LICENSING](../research/LICENSING.md#3-reuse-constraints-for-a-permissive-project)).
- Engine version varies by distribution; `tureen doctor` reports it
  (Phase 4). A compatibility checker that warns about features unavailable
  in the declared minimum is **not implemented**.

## Engine feature baselines

The project declares a target matrix; Tureen maps it to engine baselines and
warns at build time:

```jsonc
{
  "targets": ["macos-arm64", "windows-x64", "linux-x64", "android-arm64"],
  "compat": { "baseline": "2025", "warnOn": ["css", "js", "webapi"] }
}
```

Sources for baselines: Baseline data from the web-features project (to be
confirmed), WebKit release notes, WebView2/Chromium versions, Android WebView
versions. Unknown support is reported as unknown, not as supported.

## Platform-dependent features

| Feature | macOS | Windows | Linux X11 | Linux Wayland | Android | iOS |
|---|---|---|---|---|---|---|
| Tray | Yes | Yes | AppIndicator | AppIndicator (varies) | n.a. | n.a. |
| Global shortcuts | Yes | Yes | Yes | Portal only, limited | n.a. | n.a. |
| Window positioning | Yes | Yes | Yes | Restricted by compositor | n.a. | n.a. |
| Transparent windows | Yes | Yes | Compositor-dependent | Compositor-dependent | n.a. | n.a. |
| Native surfaces (experimental first slice) | S0a failed public-API WKWebView transparency (macOS 27.0.1): `available: false`, `E_UNSUPPORTED` | S0c pending: windowed transparent > Window-to-Visual (verify interleaving) > full composition only if unavoidable, or `E_UNSUPPORTED` | S0b pending: WebKitGTK RGBA over GtkGLArea; Wayland/composited X11 only, no-compositor `E_UNSUPPORTED` | Same; explicit dev CPU backend `gpu: false` only if clearly marked | n.a. v1 | n.a. v1 |
| Multi-window | Yes | Yes | Yes | Yes | Limited | Scenes (iPad) |
| Autostart | Yes | Yes | XDG autostart | XDG autostart | n.a. | n.a. |
| Deep links | Yes | Yes | `.desktop` registration | same | Intent filters | Universal links |

`os.supports(feature)` returns `true`, `false` or `"partial"` with a reason.

Native surface presentation is an experimental presentation-only first slice
([NATIVE_SURFACES](../core/NATIVE_SURFACES.md), [ADR 0017](../decisions/0017-native-surface-presentation.md)):
the control plane, core manager, PAL interface, fake-PAL tests and dev
tooling contract exist, but **no app can supply its own frames until
producer integration** and no production platform backend is available yet.
macOS failed S0a (public-API transparency) and returns `E_UNSUPPORTED`;
Linux/Windows report pending-spike reasons; mobile is unsupported in v1.
Check `surface.getCapabilities()` (requires `surface:read` and window scope)
rather than inferring support from `os.supports`, which only checks the
compiled operation platform table.
