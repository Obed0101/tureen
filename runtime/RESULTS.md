# Runtime results (Phases 2 to 10)

Evidence for the acceptance contracts of Phases 2 to 10 in the
[implementation plan](../specs/IMPLEMENTATION_PLAN.md#phases).
Raw outputs are in [`results/`](results/). Every run used a disposable
builder; no result was produced on a developer machine. The files in
`results/` come from one full run of `ci/linux.sh` and one run of
`ci/windows-cross.sh` on the Phase 5 code, plus a run of the `bench` stage
with 30 iterations. The native Windows and macOS results come from the
`windows` and `macos` jobs of the [runtime workflow](../.github/workflows/runtime.yml)
on GitHub-hosted runners.

For the matched Linux `hello` workload, per-profile ratios, missing
measurements and the six 1.0 acceptance decisions, see the
[Phase 10 comparison](../benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md)
and its [rerun after the no-GPU WebKit change](../benchmarks/results/2026-12-11-tureen-vs-tauri-linux.md).
The historical Phase 4 agent traces and Phase 5 store measurements below
are not end-to-end 1.0 acceptance tests.

## Builders

| Platform | Builder | Toolchain | WebView |
|---|---|---|---|
| Linux | Debian 13 (trixie), x86_64, 4 vCPU, 8 GB | GCC 14.2, Clang 19.1.7, CMake 3.31.6, OpenSSL 3.5 | WebKitGTK 2.54.3, GTK 3.24.49 |
| Windows (cross) | Same Linux builder | clang-cl 22.1 with MSVC 14.52 headers and libraries and Windows SDK 10.0.26100 (MSVC ABI, [ADR 0004](../specs/decisions/0004-runtime-language.md)); mingw-w64 GCC 14 as a second toolchain; Wine 10.0 | WebView2 SDK 1.0.4370.26 (headers and loader only) |
| Windows (native) | GitHub-hosted `windows-2022` image 20261129.381, Windows Server 2022 (10.0.20348) | MSVC 19.44 (`cl.exe`), CMake | WebView2 Runtime 131 (Edge user agent) |
| macOS | GitHub-hosted `macos-15-arm64` image 20261207.0585, macOS 15.8.3, Apple silicon | Apple Clang 17.0.0, Xcode 16.4 SDK | WKWebView (WebKit 605.1.15 user agent) |

Details: [linux/probe.txt](results/linux/probe.txt),
[windows/probe.txt](results/windows/probe.txt).

## Linux (`ci/linux.sh`)

| Check | Result | Status | Evidence |
|---|---|---|---|
| Release build, GCC, `-Wall -Wextra` and hardening flags | 0 warnings | **VERIFIED** | [warnings-gcc.txt](results/linux/) (empty) |
| Debug build, Clang, ASan + UBSan | 0 warnings | **VERIFIED** | [warnings-clang.txt](results/linux/) (empty) |
| Unit, property and CLI tests (JSON, URL helpers, runtime against a fake PAL, operation tables, policy engine, asset pack, `tureen` commands) | 19 of 19 pass | **VERIFIED** | [tests-release.txt](results/linux/tests-release.txt) |
| Same tests under ASan + UBSan with leak detection | 19 of 19 pass | **VERIFIED** | [tests-asan.txt](results/linux/tests-asan.txt) |
| libFuzzer, 60 s per target with ASan + UBSan | 6 targets, 0 crashes (JSON 2.5 M runs, paths 3.1 M, envelopes 587 k, scheme requests 152 k, policies 510 k, asset packs 12.0 M) | **VERIFIED** | [fuzz.txt](results/linux/fuzz.txt) |
| `hello` self-test under Xvfb (14 checks: calls, errors, bytes, cancellation, timeout, events; no `eval`, remote fetch, popups or external navigation; frozen bridge) | Pass | **VERIFIED** | [selftest-hello.json](results/linux/selftest-hello.json) |
| `stream` self-test (11 checks: 256 MiB stream, credit violations, cancel mid-stream, stream limit, no leaks) | Pass | **VERIFIED** | [selftest-stream.json](results/linux/selftest-stream.json) |
| `modules` self-test (15 checks, see [Phase 3](#phase-3)) | Pass | **VERIFIED** | [selftest-modules.json](results/linux/selftest-modules.json) |
| The three self-tests with the ASan + UBSan build | Pass, no sanitizer report | **VERIFIED** | [selftest-hello-asan.json](results/linux/selftest-hello-asan.json), [selftest-stream-asan.json](results/linux/selftest-stream-asan.json), [selftest-modules-asan.json](results/linux/selftest-modules-asan.json) |
| No listening sockets: `ss` sampled over the app process tree (app, WebKit web and network processes) during the `stream` self-test | 0 TCP or UDP listeners; the only Unix listeners are the Xvfb display | **VERIFIED** | [sockets.txt](results/linux/sockets.txt) |
| Binary size, x86_64 release (unstripped / stripped) | See the table below | **VERIFIED** | [sizes.txt](results/linux/sizes.txt) |
| IPC benchmark | See the [Phase 2 IPC report](../benchmarks/results/2026-12-10-ipc-phase2.md) | **VERIFIED** on this builder | [bench-runs.json](results/linux/bench-runs.json) |
| Idle memory without a GPU render node: no accelerated compositing, no X11 DMA-BUF renderer, and heap trimmed after load | `hello` process-tree PSS 267,209.5 → 164,270 KiB, n = 10; all self-tests, including ASan, pass with the change | **VERIFIED** on one GPU-less builder; not a protocol run | [development note](../benchmarks/results/2026-12-11-linux-idle-memory-dev.md) |
| Same change under the `hello` protocol against Tauri v2 | Tree PSS 162,073 and 161,324 KiB against 276,250 (default) and 273,890.5 KiB (optimized), n = 30 each; Tauri with the no-GPU WebKit variables 168,938 and 166,594 KiB | **VERIFIED** on GPU-less builders under Xvfb; GPU machines **UNVERIFIED** | [rerun report](../benchmarks/results/2026-12-11-tureen-vs-tauri-linux.md) |
| Start-up, `hello` first-contentful-paint against Tauri 2.13.0 on the same builder | Warm median 128.31 ms (Tureen) and 249.78 ms (Tauri), first launch 171.69 and 260.44 ms, n = 30 | **VERIFIED** on one GPU-less builder; not a protocol run | [development note](../benchmarks/results/2026-12-11-linux-startup-dev.md) |

| Binary | Unstripped | Stripped |
|---|---|---|
| `tureen-hello` | 570,016 B | 485,592 B |
| `tureen-stream` | 571,368 B | 485,592 B |
| `tureen-bench` | 608,440 B | 514,264 B |
| `tureen-modules` | 554,592 B | 473,304 B |
| `tureen-dev-runtime` | 602,192 B | 514,264 B |
| `tureen-runtime` | 637,576 B | 547,032 B |
| `tureen` (CLI) | 2,049,632 B | 1,899,008 B |

The binaries link GTK, WebKitGTK and libsoup dynamically; their sizes do not
include the system WebView. The apps grew from about 215 KB stripped in
Phase 2 to about 485 KB after the operation registry, the policy engine and
the five core modules of Phase 3 were linked in.

## Windows (`ci/windows-cross.sh`)

| Check | Result | Status | Evidence |
|---|---|---|---|
| Cross-build with clang-cl (MSVC ABI, `/W4`, `/guard:cf`, `/CETCOMPAT`, static CRT, static WebView2 loader) | 0 warnings | **VERIFIED** | [warnings-msvc.txt](results/windows/) (empty) |
| Cross-build with mingw-w64, statically linked C++ runtime | 0 warnings | **VERIFIED** | [warnings-mingw.txt](results/windows/) (empty) |
| PE hardening flags | clang-cl: `HIGH_ENTROPY_VA`, `DYNAMIC_BASE`, `NX_COMPAT`, `GUARD_CF`; mingw: the first three | **VERIFIED** | [pe-flags-msvc.txt](results/windows/pe-flags-msvc.txt), [pe-flags-mingw.txt](results/windows/pe-flags-mingw.txt) |
| Unit tests under Wine, both toolchains | 6 of 6 suites pass, 71 cases each | **VERIFIED** (Wine, not Windows) | [tests-wine-msvc.txt](results/windows/tests-wine-msvc.txt), [tests-wine-mingw.txt](results/windows/tests-wine-mingw.txt) |
| `tureen.exe` under Wine: `permissions explain`, `create`, `info`; `dev` creates the session pipe and starts the dev runtime, which exits with an error because WebView2 does not run under Wine; `build` returns `E_UNSUPPORTED` (built without `TUREEN_WIN_STORE`); `tureen-runtime.exe --version` | Pass | **VERIFIED** (Wine) | same files; [Windows dev loop](#windows-dev-loop) |
| Executable size, clang-cl release | `hello` 617,984 B; `stream` 617,984 B; `bench` 719,872 B; `modules` 611,840 B; `tureen-runtime` 753,664 B; `tureen` 813,056 B | **VERIFIED** | [sizes-msvc.txt](results/windows/sizes-msvc.txt) |
| Executable size, mingw (unstripped / stripped) | `hello` 1,816,430 / 661,504 B; `tureen-runtime` 3,813,896 / 1,613,312 B; `tureen` 3,498,675 / 1,497,088 B | **VERIFIED** | [sizes-mingw.txt](results/windows/sizes-mingw.txt) |
| The apps running on Windows with WebView2 | Pass on a hosted runner | **VERIFIED** (hosted runner) | [Windows (native)](#windows-native-hosted-runner) |
| Build with Microsoft's `cl.exe` on Windows | Pass on a hosted runner | **VERIFIED** (hosted runner) | [Windows (native)](#windows-native-hosted-runner) |

The Windows executables link the C++ runtime statically and need no extra
DLLs.

## Windows (native, hosted runner)

| Check | Result | Status | Evidence |
|---|---|---|---|
| Release build with `cl.exe` and CMake | Builds | **VERIFIED** (hosted runner) | [workflow](../.github/workflows/runtime.yml) |
| Unit tests (`ctest`) | 20 of 20 pass, including `modules` (Phase 6 modules against the fake PAL; the symbolic link, FIFO and `process` cases are POSIX only) | **VERIFIED** (hosted runner) | [unit-tests.txt](results/windows-native/unit-tests.txt) |
| `hello` self-test with WebView2 | 14 of 14 checks pass | **VERIFIED** (hosted runner) | [selftest-hello.json](results/windows-native/selftest-hello.json) |
| `stream` self-test with WebView2 | 11 of 11 checks pass | **VERIFIED** (hosted runner) | [selftest-stream.json](results/windows-native/selftest-stream.json) |
| `modules` self-test with WebView2 | 15 of 15 checks pass, including `windowVisibility` (`visible: false` in `tureen.json`, `window.show`, `window.hide`, a window created hidden) | **VERIFIED** (hosted runner), 2026-12-11 | [selftest-modules.json](results/windows-native/selftest-modules.json) |
| `desktop` self-test with the real Windows services, driven by [`ci/win_session.py`](ci/win_session.py) | 16 of 20 checks pass and 4 are skipped (below) | **VERIFIED** (hosted runner) | [selftest-desktop.json](results/windows-native/selftest-desktop.json) |
| IPC benchmark, 30 runs | See the [Windows and macOS IPC report](../benchmarks/results/2026-12-11-ipc-phase2-windows-macos.md) | **VERIFIED** (hosted runner) | [bench-runs.json](results/windows-native/bench-runs.json) |
| Executable size, `cl.exe` release (`/guard:cf`, static WebView2 loader, CMake default C++ runtime `/MD`, so the Visual C++ runtime DLLs are not included) | `hello` 438,784 B; `stream` 438,272 B; `bench` 459,776 B; `modules` 435,712 B; `tureen-runtime` 510,976 B; `tureen` 681,472 B | **VERIFIED** (hosted runner) | [sizes-msvc.txt](results/windows-native/sizes-msvc.txt) |
| `tureen dev`, agent command, signed store and `tureen build` | See [Windows dev loop](#windows-dev-loop) | **VERIFIED** (hosted runner) | [workflow run](https://github.com/Obed0101/tureen/actions/runs/48709393907) |

WebView2 differs from WebKitGTK in two ways that the Windows PAL handles:

- A response to `WebResourceRequested` with the `Cross-Origin-Opener-Policy`
  and `Cross-Origin-Embedder-Policy` headers loses `window.chrome.webview`
  and the scripts added with `AddScriptToExecuteOnDocumentCreated`. The
  bridge never starts and the self-test hits the watchdog. The PAL drops
  both headers on Windows, so pages are not `crossOriginIsolated` there.
- The `Content-Security-Policy` header blocks remote frames and fetches but
  did not block `eval` or `new Function`, also with the policy in a
  `<meta>` element and with DevTools off. The cause is unknown. The PAL
  copies the policy into a `<meta>` element of HTML responses and injects a
  script before page scripts that makes `eval`, the `Function` constructors
  and string arguments to `setTimeout` and `setInterval` throw. This narrows
  the gap; it is not engine-level enforcement. See
  [IPC](../specs/core/IPC.md).

The `desktop` self-test exercises the Windows PAL services
(`src/pal/windows/pal_win_modules.cpp`) end to end:

| Service | Windows API | What the self-test shows | Status |
|---|---|---|---|
| File dialogs | `IFileOpenDialog`, `IFileSaveDialog` | Open, save and cancel with typed paths; session grants for the chosen files | **VERIFIED** (hosted runner) |
| Message and confirm | `MessageBoxW` (OK, OK and Cancel) | Enter confirms, Esc answers no | **VERIFIED** (hosted runner) |
| Clipboard | `CF_UNICODETEXT`, `HTML Format` (CF_HTML), `PNG` | Text, HTML with its text alternative and PNG round trips | **VERIFIED** (hosted runner) |
| Window menu | Menu bar, `AcceleratorKeyPressed` | `Ctrl+Shift+K` typed into the focused window reaches the menu item | **VERIFIED** (hosted runner) |
| Popup menu | `TrackPopupMenuEx` | Keyboard pick and dismissal | **VERIFIED** (hosted runner) |
| Tray | `Shell_NotifyIconW` with the PNG icon | The icon is added and removed; click and menu pick | **VERIFIED** (hosted runner); the driver posts the taskbar's callback messages instead of clicking the icon |
| Notification | `Shell_NotifyIconW` balloon (`NIF_INFO`) | Shown; the click event carries the notification id | **VERIFIED** (hosted runner) for the call and the click handler; that the balloon or toast appears on screen is **UNVERIFIED** |
| `http.fetch` | WinHTTP, no automatic redirects, cookies or authentication | Status, headers, a redirect inside the scope, a redirect out of it, `maxBytes`, timeout and a POST | **VERIFIED** (hosted runner), loopback HTTP only; HTTPS certificate checks are **UNVERIFIED** |
| `shell.open` | `ShellExecuteExW` | Scope and scheme rejections | Opening a URL is **UNVERIFIED** (no test browser); `file:` URLs to UNC paths and executable types are refused by design |
| Drag and drop | WebView2 `postMessageWithAdditionalObjects` with `File` objects | `dragdrop.enable` and `disable` only | A real drop is **UNVERIFIED** |

Skipped checks: `shellOpen` (see above), `processRun` (`process` is not
implemented on Windows), `updaterRefusesUnsigned` (the desktop build has
no OpenSSL; the updater tests run in `build-dist`, see
[Updater on Windows and macOS](#updater-on-windows-and-macos)) and the second-launch half of `deeplink` (single instance is not
implemented on Windows; `deeplink.getCurrent` passes). Notifications are
balloons of a notification-area icon rather than toasts: toasts need an
AppUserModelID and a Start menu shortcut, which an unpackaged app does not
have. Windows 10 and 11 show a balloon as a toast.

Drops differ from Linux in one way: WebView2 hands dropped files to the
page, and a script the PAL adds forwards them to the host as `File`
objects. A page of the app can therefore also forward files the user
picked in an `<input type=file>`; the runtime filters every path by
`fs:read` and `dragdrop:receive`, as on Linux, and drops from other
origins than the app's are ignored.

The tests found two Windows bugs in the `fs` module, now fixed:
`fs.copyFile` onto the same file truncated it, and a recursive `fs.mkdir`
created missing folders above the highest folder with `fs:write`.

These runs use a hosted runner, not a Windows desktop or a user device.

## macOS

| Check | Result | Status | Evidence |
|---|---|---|---|
| Build of the Cocoa and WKWebView PAL (`src/pal/macos/pal_cocoa.mm`) and the CLI | Builds | **VERIFIED** (hosted runner) | [workflow](../.github/workflows/runtime.yml) |
| Unit tests (`ctest`) | 29 of 29 pass | **VERIFIED** (hosted runner) | [unit-tests.txt](results/macos/unit-tests.txt) |
| `hello` self-test with WKWebView | 14 of 14 checks pass | **VERIFIED** (hosted runner) | [selftest-hello.json](results/macos/selftest-hello.json) |
| `stream` self-test with WKWebView | 11 of 11 checks pass | **VERIFIED** (hosted runner) | [selftest-stream.json](results/macos/selftest-stream.json) |
| `modules` self-test with WKWebView | 15 of 15 checks pass, including `windowVisibility` (`visible: false` in `tureen.json`, `window.show`, `window.hide`, a window created hidden) | **VERIFIED** (hosted runner), 2026-12-11 | [selftest-modules.json](results/macos/selftest-modules.json) |
| IPC benchmark, 30 runs | See the [Windows and macOS IPC report](../benchmarks/results/2026-12-11-ipc-phase2-windows-macos.md) | **VERIFIED** (hosted runner) | [bench-runs.json](results/macos/bench-runs.json) |
| Binary size, arm64 release (unstripped / stripped) | See the table below | **VERIFIED** (hosted runner) | [sizes.txt](results/macos/sizes.txt) |
| Phase 6 services in the Cocoa PAL (`src/pal/macos/pal_cocoa_modules.mm`) | `test_pal_cocoa` drives the real AppKit objects: 12 of 12 cases pass (window hide and show with `orderOut:` and `orderFront:`; clipboard text, HTML and PNG; `shell.open` refusals; notifications without a bundle; menu bar and key equivalents; popup menus; message sheets; file panel set-up, cancel and confirm; dialogs that fail when their window closes; file drops; status item tray; `http.fetch` status, headers, no redirect following, `maxBytes`, timeout, POST body, no cookies, cancel) | **VERIFIED** (hosted runner) | [pal-cocoa.txt](results/macos/pal-cocoa.txt) |
| Phase 6 module tests with the fake PAL | `test_modules`: 20 of 20 cases pass, including the dialog, clipboard, shell, notification, menu, tray, drag and drop and `http.fetch` cases | **VERIFIED** (hosted runner) | [modules.txt](results/macos/modules.txt) |
| P7a `.app` staging, signing order and DMG | `test_modules` stages a fake-runtime `.app` (layout, icon, plist keys, notices, `0755`), signs Mach-O files and a nested `.app` through a fake signer in deepest-first order with hardened-runtime flags and no `--deep`, rejects a failing signer and a tool without `status: Accepted`, and creates, verifies and mounts a UDZO `.dmg`. A full `tureen build --format app`/`dmg` run with a throwaway origin and fake signer tools (real `hdiutil`) produced the JSON fields, the app zip and a verified DMG, and rejected failing codesign and notarytool paths. `ctest` passes 42 of 42 | **VERIFIED** on this Mac (macOS 27.0.1 arm64) for staging, the build flow with fake signers and DMG creation; Developer ID signing, notarization, stapling and Gatekeeper acceptance **UNVERIFIED** (0 code-signing identities) | [p7a.txt](results/macos/p7a.txt) |
| P8 integration checks | `generate` is clean (19 modules, 81 operations); `ctest` passes 42 of 42; the SDK and shim TypeScript typechecks pass; the bridge test passes 4 of 4; the link and markdownlint checks pass; the public-content check passes on Linux bash 5.2 (1257 files, 0 private terms). | **VERIFIED** for the local checks; GTK/Windows runtime behavior, real Developer ID signing/notarization/Gatekeeper, a real GUI drag and migration against a real Tauri app remain **UNVERIFIED** | [p8.txt](results/macos/p8.txt) |
| Phase 6 services with a user | Keys typed into a WKWebView window, choosing a file in the panel (the panel runs out of process and the test ends its sheet), drops from Finder, notifications from an `.app` bundle and their clicks, a user click on the status item, `http.fetch` to remote hosts: not run | **UNVERIFIED** | — |
| `updater` | Slots, trial start and rollback, and the module with OpenSSL from Homebrew | **VERIFIED** (hosted runner) | [Updater on Windows and macOS](#updater-on-windows-and-macos) |
| Single-instance forwarding | Not available on macOS | **not implemented** | [Phase 6](#phase-6) |
| `tureen create`, `tureen dev --detach` with WKWebView, `tureen snapshot`, `tureen session stop` | 6 of 6 smoke checks pass (`ci/desktop_smoke.py`) | **VERIFIED** (hosted runner) | [workflow run](https://github.com/Obed0101/tureen/actions/runs/48709393907) |

| Binary | Unstripped | Stripped |
|---|---|---|
| `tureen-hello` | 556,368 B | 415,304 B |
| `tureen-stream` | 555,776 B | 415,320 B |
| `tureen-bench` | 608,784 B | 449,064 B |
| `tureen-modules` | 547,648 B | 414,920 B |
| `tureen-runtime` | 610,048 B | 469,352 B |
| `tureen` (CLI) | 1,967,320 B | 1,762,976 B |

The macOS binaries link Cocoa and WebKit dynamically; their sizes do not
include the system WebView. Sizes come from the opt-in
[desktop bench workflow](../.github/workflows/bench-desktop.yml).

Behavior of the macOS services, where it differs from Linux:

- Notifications need an application bundle. `UNUserNotificationCenter`
  serves only processes inside an `.app` with a bundle identifier, so a
  bare binary (for example a development run) reports
  `notification.permissionState` as `unavailable` and `notification.show`
  returns `E_UNSUPPORTED`. Inside a bundle the state is `granted` until
  the user denies it; the first `notification.show` asks for permission.
- Accelerators: `Ctrl`, `CmdOrCtrl`, `Super` and `Meta` map to Command,
  `Alt` to Option. Every menu bar gets an application menu with Hide and
  Quit (Command-Q closes the windows).
- File panels have no filter menu: the union of the filter extensions
  applies.
- While `dragdrop` is enabled for a window, file drags go to the runtime
  and not to the page; other drags reach the page.
- `shell.open` with a `file:` URL refuses, after the core scope check,
  applications and other packages, files with an execute bit, scripts and
  file types that launch code or point at other files (`.command`,
  `.webloc`, `.terminal` and similar). The Linux PAL hands the URL to GIO
  without this check.
- `http.fetch` uses an ephemeral `NSURLSession` without cookies, cache or
  stored credentials, TLS 1.2 or later and no redirect following (the core
  follows redirects within the scope, as on Linux). App Transport Security
  may refuse plain `http:` to remote hosts from a bundle without an
  exception (**UNVERIFIED**); loopback `http:` works.

## Updater on Windows and macOS

The updater uses the same slots, trial start and rollback as on Linux
([update_slots.h](src/modules/update_slots.h)). What differs:

- Windows: the `.tureen-current` and `.tureen-trial` pointers are small
  files replaced with `MoveFileExW`, the lock is `LockFileEx`, and the
  launcher starts the selected slot with `CreateProcessW` in a job object
  and waits for it (Windows has no `exec`). The trial reports its first
  page through an inherited pipe handle.
- macOS: symbolic links and a pipe, as on Linux. A parent-death signal
  does not exist, so the trial watches the launcher with `kqueue` until
  it reports. The slots live in `Contents/MacOS` and hold the executable,
  the asset pack, the `Resources` files and `Info.plist`.
- The trial reports success when its first page from `tureen://app`
  loads with a 2xx status: `NavigationCompleted` in WebView2,
  `didFinishNavigation` in WKWebView, with the main document status that
  the `tureen://` scheme handler answered.

| Check | Result | Status | Evidence |
|---|---|---|---|
| Slots and launcher (`test_update_slots` with a stand-in runtime) | First start, trial commit, argument forwarding, rollback after a failed or unstartable trial, refusal of a second install before restart, broken pointers, exclusive lock; the `.app` layout on macOS | **VERIFIED** on Windows Server 2022 and macOS 15 hosted runners and on Linux | `update_slots` in `ctest` ([workflow](../.github/workflows/runtime.yml)) |
| Updater module with OpenSSL | `updater_signed_manifest` in `test_modules`: signature and hash checks, downgrade refusal, staging and `{target}` in the endpoint | **VERIFIED** on the hosted runners (OpenSSL from vcpkg on Windows, Homebrew on macOS) | `Updater module tests` steps in the workflow |
| Packaged app end to end (`ci/update_e2e.py`) | `tureen build` 1.0.0, 2.0.0 and a broken 3.0.0 on a `full` runtime; `tureen publish` to a loopback server; 1.0.0 installs 2.0.0, the trial loads and is kept, a changed manifest fails with `E_SIGNATURE`, the broken 3.0.0 rolls back to 2.0.0; `publish` refuses an untrusted key | **VERIFIED** on Linux (Xvfb) and on the Windows Server 2022 and macOS 15 hosted runners | `update-e2e.txt` (Linux `dist` stage), `Updates end to end` steps in the workflow |
| Packaged runtime on real hardware | A user's machine, antivirus, SmartScreen, Gatekeeper | **UNVERIFIED** | — |
| macOS code signature | Files written to `Contents/MacOS` break `codesign --verify` of a signed bundle; a notarized app that updates itself this way is **UNVERIFIED** with Gatekeeper | **UNVERIFIED** | — |
| Updater in released runtimes | The release pipeline ships a Windows runtime without OpenSSL and no macOS runtime, so a released Windows or macOS runtime has no updater | **not implemented** | [releasing](../docs/guides/releasing.md) |

The end-to-end test found three faults that the slot and module tests did
not, all fixed in the same change:

- Windows: WebView2 creates `<exe>.WebView2` next to the executable, and
  the updater refused it as a non-flat package (`E_IO`). The slot now
  skips it, and every slot uses the base folder through
  `WEBVIEW2_USER_DATA_FOLDER`.
- macOS: WKWebView reports the `tureen://` main document to the
  navigation-response callback without an HTTP status, so every trial
  rolled back. The scheme handler now records the status.
- minisign 2.0 (installed by Homebrew) writes `.minisig2` signatures in a
  format Tureen does not verify; `tureen publish` stops with
  `E_SIGN_FAILED`, and the job pins minisign 0.12.

## Windows dev loop

`tureen dev`, the agent commands, the store and `tureen build` run on
Windows with the same protocol and CLI behavior as on Linux. The session
listens on a named pipe that only the current user can open, not on TCP
([IPC](../specs/core/IPC.md#local-dev-transport)). The `windows` job of the
[runtime workflow](../.github/workflows/runtime.yml) builds the CLI with
`-DTUREEN_WIN_STORE=ON` (OpenSSL 3 and zlib from vcpkg) and runs
`ci/desktop_smoke.py` on a GitHub-hosted `windows-2022` runner
([run](https://github.com/Obed0101/tureen/actions/runs/48709393907)):

| Check | Result | Status |
|---|---|---|
| `tureen create` (vanilla) | Pass | **VERIFIED** (hosted runner) |
| `tureen dev --detach` starts a session with the WebView2 dev runtime | Pass; `session list` shows it | **VERIFIED** (hosted runner) |
| Agent command: `tureen snapshot` | Returns the page tree with the `Increment` button | **VERIFIED** (hosted runner) |
| `tureen session stop` | The session is gone from `session list` | **VERIFIED** (hosted runner) |
| `tureen-release` origin signed with minisign 0.12, `tureen cache import` | Signature verified; 193,454 B fetched into a 515,198 B store entry | **VERIFIED** (hosted runner) |
| `tureen runtime list`, `tureen cache verify` | Pass | **VERIFIED** (hosted runner) |
| `tureen build --offline` | `.zip` of 221,079 B with `<slug>/<slug>.exe`, `<slug>/<slug>.tpak` and `THIRD_PARTY_NOTICES.txt`; the packaged executable prints its version | **VERIFIED** (hosted runner) |
| A corrupt store blob | `tureen cache verify` exits 6 with `E_STORE_CORRUPT` | **VERIFIED** (hosted runner) |
| Build with clang-cl and mingw-w64 (`ci/windows-cross.sh`) | 0 warnings | **VERIFIED** |

Not covered or not available on Windows:

- The pipe's DACL, the server process check and the rejection of another
  user's process are not tested by a second account (**UNVERIFIED**).
- `tureen dev` with Vite (`node` with `node_modules/vite/bin/vite.js`):
  **UNVERIFIED**. `tureen screenshot` returns `E_UNSUPPORTED` because the
  Windows PAL has no screenshot (**not implemented**).
- State operations, `dev.edit` source mapping, the console location map,
  `tureen test`, remote build workers, the local `devices.install` MCP tool and the `nsis` and
  `msi` formats on a Windows host: **not implemented**.
- Runtime downloads over HTTPS (`runtime fetch`, online `tureen build`)
  were not exercised on Windows; the smoke test imports a local origin
  (**UNVERIFIED**). The CLI uses the Windows certificate store through
  OpenSSL 3.2 or later.
- Paths are handled as ANSI strings: projects under paths with characters
  outside the active code page are **not implemented**.
- The store needs OpenSSL 3 and zlib for the target; the release build
  without them keeps returning `E_UNSUPPORTED` for the store commands.

## Phase 2 acceptance

| Criterion | Status |
|---|---|
| `hello` and `stream` run on 3 desktops | Linux **VERIFIED**; Windows and macOS **VERIFIED** on GitHub-hosted runners ([Windows](#windows-native-hosted-runner), [macOS](#macos)) |
| IPC benchmarks published | Linux **VERIFIED** ([report](../benchmarks/results/2026-12-10-ipc-phase2.md)); Windows and macOS **VERIFIED** on GitHub-hosted runners ([report](../benchmarks/results/2026-12-11-ipc-phase2-windows-macos.md)) |
| Fuzzers running in CI | **VERIFIED** in `ci/linux.sh`, which the CI workflow calls |
| No listening sockets | **VERIFIED** on Linux |

Phase 2 is complete on Linux, and `hello` and `stream` pass on Windows and
macOS hosted runners. The IPC benchmark ran 30 times on each hosted
runner; those VMs are noisy and are not user hardware. Runs on user
devices are tracked in the [target matrix](../specs/product/TARGET_MATRIX.md).

## Phase 3

| Criterion | Result | Status | Evidence |
|---|---|---|---|
| Generated SDK and docs in sync (CI check) | The `generate` stage regenerates `src/generated/`, `sdk/api/src/` and `docs/reference/` from `ops/*.json` and fails on any difference: "generated files: up to date"; `tsc --noEmit` on the SDK: no errors | **VERIFIED** | [sdk-tsc.txt](results/linux/sdk-tsc.txt) (empty) |
| Property tests for permission enforcement | `test_policy` (16 cases, including randomized properties: glob matching agrees with a reference matcher, adding a deny rule never allows more, windows do not share grants) and the `fuzz_policy` target | **VERIFIED** | [tests-release.txt](results/linux/tests-release.txt), [fuzz.txt](results/linux/fuzz.txt) |
| `permissions explain` works | CLI tests for allowed, missing capability, deny wins, scope denied, default scope, invalid arguments and unknown operation; also run under Wine | **VERIFIED** | [tests-release.txt](results/linux/tests-release.txt) |
| `app`, `window`, `event`, `path`, `os` modules | The `modules` self-test calls each module in a real WebView: app info, OS info and feature checks, paths, the calling window, a call without a grant, deny rules, missing allow rules, invalid arguments, an unknown window, an isolated second window, window visibility, an app event and the CSP from the manifest | **VERIFIED** on Linux | [selftest-modules.json](results/linux/selftest-modules.json) |
| Hidden windows: `visible` in `tureen.json` and `window.create`, `window.show`, `window.hide` | The `windowVisibility` check of the `modules` self-test: a window declared with `"visible": false` opens hidden in a packaged run, `window.show` and `window.hide` change `visible` without closing it, a window created hidden loads and runs its page, `window.focus` shows it, and the calling window hides and shows itself. `test_modules` (`window_visibility_and_dev_origin`) and `test_runtime` check the same against the fake PAL, and that `window.create` loads from the dev server origin when one is set and from `tureen://app` otherwise | **VERIFIED** on Linux, 2026-12-11; **VERIFIED** (hosted runner) on Windows and macOS, 2026-12-11, see their sections; Android and iOS return `E_UNSUPPORTED` | [selftest-modules.json](results/linux/selftest-modules.json) |

The security review of the policy engine by a maintainer is still open.

## Phase 4

| Criterion | Result | Status | Evidence |
|---|---|---|---|
| Local CSS update < 500 ms p95 | Static files (no dev server): p95 **55.8 ms** (p50 47.6, max 61.4), 50 edits. Vite 7: p95 **14.1 ms** (p50 11.8, max 40.9), 50 edits. Time from the file write to the change being visible in the page | **VERIFIED** on this builder under Xvfb | [devloop-static.json](results/linux/devloop-static.json), [devloop-vite.json](results/linux/devloop-vite.json) |
| An agent completes the scripted local task via CLI | Phase 8 rerun: create the app, encounter the fixture fault, find it in the error log, fail the named counter test, repair and pass the same test | **VERIFIED** on Linux | [agent-task-cli.json](results/linux/agent-task-cli.json) |
| Same task via MCP (`tureen mcp serve --stdio`) | The agent creates and repairs through MCP; only fixture setup injects the fault | **VERIFIED** on Linux | [agent-task-mcp.json](results/linux/agent-task-mcp.json) |
| `tureen doctor` | Finds the project, grants, frontend, dev runtime and display | **VERIFIED** | [doctor.txt](results/linux/doctor.txt) |
| CLI output for people and agents | Grouped help, `help --json`, "did you mean", `hint`/`docs`/`exit` in JSON errors, `NO_COLOR` and `TERM=dumb`, doctor table with WebView and store checks, `tureen dev` status view under a pseudo-terminal | **VERIFIED** on Linux (release and ASan); portable cases pass on the hosted Windows and macOS runners; the dev status view is **UNVERIFIED** on Windows | `cli_ui`, `cli_help_json`, `cli_did_you_mean`, `cli_unknown_option`, `cli_error_json`, `cli_doctor_table` in [CMakeLists.txt](CMakeLists.txt) |

Other dev loop timings (p95, observed in the page): full reload 54.5 ms
static and 44.9 ms with Vite (10 edits each); manifest change with windows
recreated 165.0 ms and 172.8 ms (3 edits each). With Vite, the host-side
CSS timing has a p95 of 169 ms because Vite's client sometimes confirms the
update late; the page sees the change earlier, so the table uses the time
observed in the page. The agent task is a scripted client, not a language
model; it checks the commands and tools, not an agent's success rate.

## Phase 5

| Criterion ([RUNTIME_DISTRIBUTION](../specs/core/RUNTIME_DISTRIBUTION.md#acceptance-criteria-phase-5)) | Result | Status | Evidence |
|---|---|---|---|
| 50 projects on one runtime version add less than 1 MB of native artifacts per project | 0 B native, 227 B of metadata per project; the store grew 2,401 B over 49 projects | **VERIFIED** | [storage report](../benchmarks/results/2026-12-10-storage-phase5.md) |
| `tureen build` of the reference app under 5 s, frontend build excluded | 82 ms (`modules` app, `tar.gz`); 81 ms median over 50 builds | **VERIFIED** on this builder | [dist.txt](results/linux/dist.txt), [storage.json](results/linux/storage.json) |
| Tampered blob, manifest or signature rejected with a clear error | Blob, manifest (one byte), trusted comment, another artifact's manifest and an untrusted key: exit 6 with the reason; missing signature and an unknown CA: exit 5; plain `http`: refused | **VERIFIED** | [dist.txt](results/linux/dist.txt) |
| Two builds from the same inputs are byte-identical | Same SHA-256 for a rebuild and for a build after the store was repaired | **VERIFIED** | [dist.json](results/linux/dist.json) |
| `tureen cache gc` keeps the store under its budget without breaking a registered project | Locked and newest versions kept; `--max-size` never removes a locked runtime and reports `overBudget`; an offline build after GC works; a download over budget runs GC | **VERIFIED** | [dist.txt](results/linux/dist.txt) |
| Storage benchmark published | [Report](../benchmarks/results/2026-12-10-storage-phase5.md) | **VERIFIED** | [storage.json](results/linux/storage.json) |

The `dist` stage passes 38 of 38 checks over a private HTTPS origin with a
throwaway minisign key. Signed downloads fetch 397,746 B (zstd) into a
1,065,184 B store entry in 61 ms; the packaged `modules` app (245,700 B)
passes its 13 self-test checks when run from the archive; `cache import`
works without a network; corrupted store blobs are found by `tureen cache
verify` and repaired by the next online build.

On Windows, `tureen build`, `cache import` and `cache verify` pass on a
hosted runner when the CLI is built with `-DTUREEN_WIN_STORE=ON`
([Windows dev loop](#windows-dev-loop)); without it they return
`E_UNSUPPORTED` (exit 4). The Windows `.zip` built on Windows has been
extracted and its executable run with `--version`; the packaged app was
not started with its WebView there (**UNVERIFIED**). The macOS `.app`
staging helper, signing order (fake signer) and DMG creation are
**VERIFIED** on macOS in [P7a](#macos); launching that bundle and
Gatekeeper are **UNVERIFIED**.

## Phase 6

| Criterion ([plan](../specs/IMPLEMENTATION_PLAN.md#phase-6--standard-modules)) | Result | Status | Evidence |
|---|---|---|---|
| Every module has tests | 20 of 20 unit test binaries pass, including `test_modules` (scopes, session grants, module settings, deeplink and single instance with the fake PAL); the `desktop` app runs 20 live checks, one or more per module, under Xvfb and a D-Bus session | **VERIFIED** on Linux | `linux.sh` stages `test` and `apps` |
| The same checks under ASan and UBSan | `hello`, `stream`, `modules` and `desktop` pass with sanitizers | **VERIFIED** on Linux | `linux.sh` stage `apps` |
| Tests on all desktop platforms | macOS: the Cocoa PAL services pass `test_pal_cocoa` and the `modules` tests on a hosted runner, except single-instance forwarding ([macOS](#macos)). Windows: `test_modules` and the `desktop` self-test with the real services pass on a hosted runner, except `process` and single instance; the updater passes in the OpenSSL build ([Updater on Windows and macOS](#updater-on-windows-and-macos)) ([Windows (native)](#windows-native-hosted-runner)) | **VERIFIED** on macOS and Windows (hosted runners) | [module catalog](../specs/core/API_DESIGN.md#module-catalog) |
| Docs and examples | Generated reference for 14 modules and a [module guide](../docs/guides/modules.md) with one example per module | **VERIFIED** | [reference](../docs/reference/README.md) |
| `todo` and `files` reference apps complete | `todo`: store, save dialog with a session grant, a denied write outside the grant, menu accelerator; `files`: folder pick grants the tree, clipboard, drag and drop, grant revocation | **VERIFIED** on Linux | `linux.sh` stage `apps` |

The release runtime keeps the `minimal` profile by default and refuses a
`tureen.json` with `modules`; a `full` runtime runs the `desktop` app from a
package. Optional modules link only into apps that use them: stripped
`tureen-hello` is 575,704 B, `tureen-modules` 559,320 B, `tureen-runtime`
(minimal) 637,144 B and `tureen-dev-runtime` (full) 1,215,872 B.

A first full run failed one check, `windowSelf`, because GTK applies a
resize asynchronously; `window.getInfo` now reports the requested size until
the window manager confirms it.

## Phase 7

| Criterion ([gates](../specs/devloop/REMOTE_DEVELOPMENT.md#acceptance-criteria-phase-7)) | Result | Status | Evidence |
|---|---|---|---|
| Pair Android by QR on the same Wi-Fi in under 30 s | The dev flavor has a QR and paste enrollment client over pinned mutual TLS 1.3 with a Keystore identity; the Linux peer enrolled a JVM receiver, sent two revisions and revoked it | **not verified**: needs a phone; no timing | [pair-trust.txt](results/android/pair-trust.txt), [pair-wire.txt](results/android/pair-wire.txt) |
| Pair over USB with no network | `tureen pair --usb` maps an adb reverse port and offers on loopback only; the same client enrolls over it | **not verified**: needs a phone | [lifecycle trace](results/pairing/linux-lifecycle.json) (host side) |
| Install the Android dev build from Linux, macOS and Windows | Both flavors build and pass manifest and signature checks; the emulator smoke test returns skip without KVM | **not verified**: no KVM, no phone, no macOS or Windows host | [boot.txt](results/android/boot.txt) |
| Linux starts an iOS dev build on a macOS worker and installs it | Worker adapter, staging and the device check driver; contract tests pass against Apple tool stand-ins | **not verified**: needs a Mac, a signing identity and an iPhone | [linux-worker-contract.txt](results/ios/linux-worker-contract.txt), [device status](results/ios/linux-macos-device.json) |
| No non-loopback listeners outside pairing and device sessions | See the listener table below | **VERIFIED** on Linux for the sampled components | [sockets.txt](results/linux/sockets.txt) |
| LAN CSS edit visible in under 1 s p95 on a paired phone | 122.2 ms p95 to two paired Linux previews on one machine | **not verified** on a phone over Wi-Fi | [linux-static.json](results/pairing/linux-static.json) |

### Listener evidence

| Observation | Linux result |
|---|---|
| Idle components | **VERIFIED** in [socket samples](results/linux/sockets.txt): no TCP/UDP listeners for the stream app or static dev session; the idle worker listened only on IPv4 loopback. |
| Worker opt-in | **VERIFIED** in the [worker test](results/linux/worker.txt): non-loopback requests without the extra flag were rejected. A wildcard bind with the flag succeeded and closed on stop. A pending signing job retained only its loopback listener. |
| Pairing and preview | **VERIFIED** in the [lifecycle trace](results/pairing/linux-lifecycle.json): LAN offers refused connections after expiry or cancellation. Two active device profiles each had one non-loopback listener; the host had none. The tested endpoints refused connections after explicit stop or revocation. |
| Reload | **VERIFIED** only on one machine: the [12-edit benchmark](results/pairing/linux-static.json) measured 122.2 ms p95 to both Linux windows, not a phone over Wi-Fi. |

The listener observations do not close the [Phase 7 gates](../specs/devloop/REMOTE_DEVELOPMENT.md#acceptance-criteria-phase-7).
The explicit worker opt-in permits a LAN listener between jobs. Socket
samples are not a continuous trace of every component. Android QR timing,
offline physical USB, mobile installs and phone Wi-Fi latency are
**UNVERIFIED** by this run.

## Phase 8

| Criterion ([agents](../specs/agents/AGENT_PROTOCOL.md#acceptance-criteria-phase-8), [testing](../specs/agents/TESTING.md#acceptance-criteria)) | Result | Status | Evidence |
|---|---|---|---|
| An agent creates, runs, inspects, tests and fixes an app through the CLI or MCP | Scripted clients: injected fault, error log, failing named test, failure evidence, repair with `dev.edit`, passing retest; 20 tool calls each | **VERIFIED** on Linux | [CLI](results/linux/agent-task-cli.json), [MCP](results/linux/agent-task-mcp.json) |
| Two independent MCP clients | Official Python and Go SDKs negotiate, list 27 tools and read structured results | **VERIFIED** on Linux | [mcp-clients.json](results/linux/mcp-clients.json), [mcp-sdk.json](results/linux/mcp-sdk.json) |
| Tool catalog fits the context budget | 17,739 bytes, about 4,435 tokens (estimated, below 8,000) | **VERIFIED** | [mcp-schema-budget.json](results/linux/mcp-schema-budget.json) |
| WebView test suites, failure evidence and hermetic replay | Three example suites pass; evidence redaction, hashes and tamper checks pass; 10 replays give one DOM digest | **VERIFIED** on Linux | [agenttests.txt](results/linux/agenttests.txt) |
| Same suites on macOS and Windows | Not run | **not verified**: needs hosts | — |

The repair clients are scripted. These results are not a measure of a
model's success rate.

## Phase 9

**VERIFIED** at `31f3de461821381befa69439896c668057be24e9`: an untagged
Linux run of `STAGES=supply` passed four CI policy tests, 48 distribution
checks and three supply regression tests. The [retained verdict](results/linux/supply.txt)
also records successful release output checks. The tag-key check did not
run. This is not evidence of a hosted nightly, signed release or external audit.
The integrated tree also passed the full Linux run (`generate` through
`supply`): unit, sanitizer, fuzz, app, socket, dev loop, distribution and
supply checks, with the [verdict](results/linux/supply.txt) above.
The release stages (`build test dist supply`) also pass in an Ubuntu
22.04 container with WebKitGTK 2.50 and gcc 11. The CLI and both runtimes
need glibc 2.34, within the 2.35 floor that the release workflow now
enforces ([evidence](results/linux/ubuntu-22.04.txt)).
A later run of `STAGES="build dist supply"` at `895c911` also laid out
the unsigned release candidate (21 files, three to sign), signed it with a
throwaway key, imported both profiles with a CLI that trusts only that key
and saw `E_SIGNATURE` for a manifest altered after signing. The real
signature is a maintainer step ([releasing](../docs/guides/releasing.md)).

| Criterion ([plan](../specs/IMPLEMENTATION_PLAN.md#phase-9--hardening-and-supply-chain)) | Result | Status | Evidence |
|---|---|---|---|
| Release verification checks | Dist checks with tampering, dev-only store refusal, dev-call denials and listener sampling on packaged apps | **VERIFIED** on Linux | [supply.txt](results/linux/supply.txt), [procedure](../specs/security/RELEASE_CHECKS.md) |
| SBOM and provenance | SPDX and CycloneDX for every shipped subject, compared to independent digests; provenance is produced by the release workflow | SBOMs **VERIFIED** on Linux and the Windows cross-build; hosted provenance **not verified** | [supply.txt](results/linux/supply.txt), [Windows SBOMs](results/windows/) |
| Updater with rollback | A trial update must load its first page; a failed load starts the previous slot | **VERIFIED** on Linux; slot tests **VERIFIED** on Windows and macOS hosted runners | `dist` stage, [Updater on Windows and macOS](#updater-on-windows-and-macos) |
| Fuzzing campaign | 17 targets with seeds, a coverage note and a sharded nightly workflow | Smoke runs **VERIFIED**; hosted nightly **not verified** | [COVERAGE.md](fuzz/COVERAGE.md), [fuzz.txt](results/linux/fuzz.txt) |
| Plugin C ABI v1 frozen | A frozen-header plugin loads and passes table, version and callback checks | **VERIFIED** on Linux | `test` stage |
| External audit published, high findings fixed | Scope, audit package checklist, code map and finding record written; no audit done | **not done**: needs an independent auditor | [audit scope](../specs/security/AUDIT_SCOPE.md) |
| Release pipeline fully automated | Workflows pin actions by commit, keep evidence and upload an unsigned candidate; signing rehearsed with a throwaway key; no tagged, signed release has run | **not verified** | `.github/workflows/release.yml` |

## Phase 10

| Item | Result | Status | Evidence |
|---|---|---|---|
| Migration tools | `tureen migrate` for Tauri and Electron projects with a report of what it cannot convert | **VERIFIED** on Linux | `migrate` stage |
| Tauri port report and stubs | `tureen migrate --report` inventory with a status per item, `--stubs` operation definitions accepted by `tureen-opgen` and C++ handlers that compile, safe `invoke` renames, on a synthetic fixture under ASan/UBSan; the generated handlers are not loaded by the prebuilt runtime (**not implemented**) | **VERIFIED** on Linux; other projects **UNVERIFIED** | `migrate` stage (`cli_migrate_port`, `fuzz_migrate`) |
| Package formats | tar.gz, deb, rpm, AppImage, zip, NSIS and MSI built; Linux formats installed and self-tested | **VERIFIED** on Linux; NSIS and MSI not installed on Windows | [packages.txt](results/linux/packages.txt) |
| Preview runtime | One Linux Preview runner serves two projects and refuses three wrong profiles | **VERIFIED** on Linux | [packages.txt](results/linux/packages.txt) |
| CLI installers and package recipes | `install.sh`, the npm wrapper, `.deb`, `.rpm`, AUR `tureen-bin`, the AUR source package and the Nix flake installed and ran the CLI from a candidate signed with a throwaway key; altered, foreign-key and other-version downloads were refused. The AUR source package builds against OpenSSL 4.0 | Linux methods **VERIFIED** (Debian 13 host; Arch Linux, Fedora 45 and Nix containers); Homebrew, `install.ps1`, Scoop and winget **UNVERIFIED** | [install.txt](results/linux/install.txt), [install-aur-source.txt](results/linux/install-aur-source.txt), [installing](../docs/guides/installing.md#status) |
| Full benchmark report and 1.0 criteria | 2 of 6 criteria met on Linux (storage, agent loop); the others are not met or lack data | **reported** | [Tureen versus Tauri](../benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md#product-10-decisions) |

## Native extensions (ADR 0017)

Milestone 1 sidecar extensions were implemented after the runs above. These
rows record the test suite added with the implementation; they were run on
a Linux development host on 2026-12-15, not yet on the hosted CI matrix.

| Check | Result | Status | Evidence |
|---|---|---|---|
| Package model, strict plugin manifests/ops, registry limits, `minRuntime` checks, lockfile v2 parsing/migration, registry generation and binary staging | `test_plugin` (27 cases), `test_plugin_dist` (2 cases), `cli_plugin`, `cli_plugin_dev_origin` and `bridge_upload` (9 tests) pass | **VERIFIED** on Linux locally; Windows/macOS hosted-runner evidence tracked below | `plugin_runtime`, `plugin_dist`, `cli_plugin`, `cli_plugin_dev_origin`, `bridge_upload` in `ctest` |
| POSIX supervisor: `posix_spawn` descriptor containment, handshake timeout start failure, duplicate welcome/wrong-direction frame protocol errors, bounded cancellation tombstones, JSON/body/bytes calls, output stream credits, cancel/timeout, crash backoff/quarantine, protocol violations, stderr bounds, shutdown process-group kill, window-scoped cancellation, user-grant policy | `test_plugin` passes; ASan/UBSan build passes | **VERIFIED** on Linux locally; hosted CI pending | `runtime/tests/test_plugin.cpp` |
| C++ helper cancellation/input streaming, generated TypeScript bindings and WebKitGTK example self-test | `cli_plugin_example` locks, verifies, regenerates bindings, typechecks, invokes JSON/output/input/bytes operations from TypeScript in WebKitGTK, uploads a lazy 2 MiB stream larger than the window, checks partial consume and `AbortSignal` cancellation, and checks inspector/log metadata; `plugin_runtime` cancels active helper calls, checks tombstone cleanup and exercises runtime input-stream backpressure/errors | **VERIFIED** on Linux under Xvfb; hosted CI pending | `runtime/tests/cli/plugin_example.py`, `runtime/tests/bridge_upload.mjs`, `examples/native-extensions/hello` |
| Dev relock/reload | `cli_plugin_dev_reload` changes a locked ops file while a call hangs, relocks, sees the old call cancel with `E_CANCELLED`, starts a new generation and completes a new call | **VERIFIED** on Linux under Xvfb; hosted CI pending | `runtime/tests/cli/plugin_dev_reload.py` |
| Packaged plugin build (`tureen build`) | `dist_check.py` builds the hello example with its sidecar and checks lockfile v2, format 1/2 asset packs, staged sidecar layout, both sign-hook targets and the packaged self-test | Added to `dist` stage; **UNVERIFIED** locally (needs minisign release fixture) | `runtime/ci/dist_check.py`, `runtime/ci/linux.sh` |
| Sidecar protocol/package fuzzer | `fuzz_sidecar` builds and runs in the libFuzzer inventory | **VERIFIED** for the local smoke run; hosted nightly pending | `runtime/fuzz/fuzz_sidecar.cpp` |
| JS-to-native input stream ports (M2) | Page `ReadableStream`/bytes sources upload through pull-demand `upload-pull` messages and `/__tureen/upload`; sidecar credits, backpressure, page cancel/error, sidecar early close, idle timeout, cancel/navigation credit races and call/context lifetime covered by `plugin_runtime` (27 cases), `bridge_upload` (9 tests), `cli_plugin`, `cli_plugin_dev_origin` (Vite-style loopback origin routes call/upload/stream through the token-protected dev server) and the WebKitGTK example (2 MiB lazy upload, partial consume, AbortSignal). On the Windows hosted runner, the packaged hello example self-test (`hello.upload`, output stream, binary channel) passes on WebView2 | **VERIFIED** on Linux (WebKitGTK) and Windows (WebView2); macOS WKWebView upload engine check **UNVERIFIED** | `runtime/tests/test_plugin.cpp`, `runtime/tests/bridge_upload.mjs`, `runtime/tests/cli/plugin_example.py`, `runtime/tests/cli/plugin_dev_origin.py`, Windows desktop_smoke.py plugin self-test (923957e) |
| Windows sidecar backend and macOS POSIX/staging runs (M3) | Windows hosted runner (923957e): all unit tests including `plugin_runtime` (27 cases), `test_plugin_dist` (2 cases), app self-tests, plugin lock/build with fake signer, archive layout/both sign markers, format 2 registry and the packaged WebView2 plugin self-test pass. macOS hosted runner (ea116f9): `plugin_runtime` (27 cases), `plugin_dist` (2 cases), macOS staging/codesign unit tests and app self-tests pass. Real Apple Developer ID signing/notarization was not run | **VERIFIED** on Windows and macOS hosted runners for supervisor, staging and fake-signer contract; real macOS notarization and macOS WKWebView M2 upload engine **UNVERIFIED** | [runtime workflow](../.github/workflows/runtime.yml) logs for 923957e (Windows) and ea116f9 (macOS) |
| Media-scale benchmark (M4) | Not run in this environment: needs a reference media sidecar and dedicated disposable Linux/macOS/Windows benchmark builders under `BENCHMARK_METHODOLOGY` (1080p/4K frame, chunk/window matrix, CPU/memory/cancellation/crash-recovery reports); local host measurements are not publishable evidence | **UNVERIFIED** | — |

## C++ safety profile, stage 1

[Profile](../specs/security/CPP_SAFETY_PROFILE.md) and
[ADR 0018](../specs/decisions/0018-layered-cpp-memory-safety.md), stage 1.
The code is in the tree. Linux results come from one run of
`STAGES="markers build test sanitize safety tsan"` on a disposable builder
(Debian 13, GCC 14.2, Clang 19.1.7, 4 vCPU). macOS, iOS, Android and Windows
rows stay **UNVERIFIED** until CI runs them.

| Item | Implemented | Status |
|---|---|---|
| Layer 0 flags: `-ftrivial-auto-var-init=zero`, `-fstack-clash-protection`, `-fcf-protection=full`, `-mbranch-protection=standard`, the trapping UBSan subset (`runtime/cmake/hardening.flags`), each applied only if the compiler accepts it; unavailable flags are listed in `tureen-hardening.txt` | `runtime/cmake/Hardening.cmake` | **VERIFIED** on Linux x86-64 with GCC 14: all applied except `-mbranch-protection` (Arm only, reported unavailable as designed); other platforms **UNVERIFIED** |
| Library hardening by standard library (`_LIBCPP_HARDENING_MODE_FAST`, `_GLIBCXX_ASSERTIONS`); `_FORTIFY_SOURCE=3` also with no build type when the flags optimize; sanitizer and fuzz builds skip the trapping subset and FORTIFY | `runtime/CMakeLists.txt` | **VERIFIED** for libstdc++: `_GLIBCXX_ASSERTIONS` and `_FORTIFY_SOURCE=3` applied, 39 of 39 release tests pass and 39 of 39 ASan and UBSan tests pass; libc++ **UNVERIFIED** |
| iOS build reads the same flag list and tests each group with the SDK compiler | `runtime/ci/ios-build.sh` | **UNVERIFIED**; needs a macOS worker |
| Verifiers: compile commands (Linux GCC release, both Windows cross builds) and ELF RELRO, NX, stack protector (PIE reported only) | `runtime/ci/check_hardening.py` | **VERIFIED** on Linux: 66 first-party compile commands match the report; 7 binaries have RELRO and BIND_NOW, NX, a stack protector and PIE. Windows cross builds **UNVERIFIED** |
| Layer 1 warnings (`-Wunsafe-buffer-usage`, `-Wthread-safety`, `-Wdangling`, `-Wreturn-stack-address`, `-Wlifetime-safety-permissive`) and clang-tidy, report only, with counts per directory | `STAGES=safety`, CI job `safety-report` | **VERIFIED** baseline with Clang 19: 588 unique first-party findings (`cli/src` 161, `runtime/src/modules` 125, `runtime/src/pal/linux` 122, `runtime/apps/devruntime` 75, `runtime/src/core` 63, `runtime/src/pairing` 35, others 7); 289 are unsafe buffer usage. Not triaged |
| Layer 2 helpers with unit tests, not used outside tests | `runtime/src/safety/`, `runtime/tests/test_safety.cpp` | **VERIFIED**: `safety` test passes with GCC release, with ASan and UBSan, and under ThreadSanitizer. ASan found a destruction-order bug in the first version of the test itself, now fixed |
| Marker check and budget | `scripts/check-unsafe-markers.py`, `runtime/src/safety/unsafe_budget.txt` | **VERIFIED**: 6 regions in 2 files, all within budget |
| ThreadSanitizer unit tests and `hello` self-test, report mode | `STAGES=tsan`, option `TUREEN_TSAN`, CI job `tsan` | **VERIFIED** to run: 39 of 39 unit tests pass with no report; the `hello` self-test passes. The stage counts 70 reports; the ones inspected come from uninstrumented system libraries (WebKitGTK, GLib, `malloc`), likely false positives. Not triaged |
| Before and after measurements of Layer 0 (startup, memory, size) | Not done | **not implemented** |
| Warnings as errors, required checks, migration of the hotspots (stages 2 and 3) | Not started | **not implemented** |

## Integrated C++ safety checks

These results supersede the stage 1 snapshot only for the revisions and
checks listed. They do not certify a release.

- **VERIFIED** at `d12c947`: [Linux CI](https://github.com/Obed0101/tureen/actions/runs/50546409198)
  passed 53/53 release tests and 53/53 ASan + UBSan tests. The report-only
  TSan job did **not** pass its workload: three plugin tests failed and the
  hello JSON was empty, despite a zero report count.
- **VERIFIED** in the [next TSan run](https://github.com/Obed0101/tureen/actions/runs/51514111110):
  the job failed on the test and app errors. The six GTK app logs report a
  mutex unlock from the Pango FreeType backend. The change to distinguish
  the backend from other Pango libraries needs a fresh run.
- **VERIFIED** diagnostic inventories: [initial](https://github.com/Obed0101/tureen/actions/runs/50544000773)
  883 unique locations, 329 compiler buffer warnings; [integrated core](https://github.com/Obed0101/tureen/actions/runs/51514326578)
  732 and 273; [CLI migration](https://github.com/Obed0101/tureen/actions/runs/51514707830)
  416 and 113. These counts include overlapping checks, not distinct bugs.
- **VERIFIED** at `91c8aa6` on a disposable Linux builder with GCC 14.2:
  53/53 release tests passed with zero build warnings. This result does not
  cover the later warnings-as-errors change.
- **VERIFIED** on 2026-12-24 at `ea7cc88` ([runtime CI](https://github.com/Obed0101/tureen/actions/runs/51523817775)):
  Linux passed 53/53 release and 53/53 ASan + UBSan tests, the 60-second
  campaigns per fuzz target, six release app tests and four ASan app tests.
  The release build emitted no warnings. The marker check counted 28 regions
  in 21 files. The Linux Clang report listed 14 locations, none blocking.
  This does not verify Clang analysis of other platform backends.
- **VERIFIED** in the same run: macOS and Windows cross builds passed.
  Native Windows passed 35/35 tests but failed to build the CLI with the
  store (C4456 in `permissions.cpp`). TSan passed 53/53 tests and four of
  six GTK apps. `desktop` and `todo` exited with code 66 before producing
  JSON. The job failed with two reports.
- **VERIFIED** at `9e98910` on a disposable Linux builder: `STAGES=ios-host`
  passed seven worker tests, 4,096 seeded asset-path cases and both native
  host tests. This did not build the iOS app or run an Apple SDK.
- **VERIFIED** at `fccb0de` on a disposable Linux builder: Android passed
  the bridge test and four portable tests. The NDK built the arm64-v8a and
  x86_64 libraries. The verifier checked 24 compile commands per ABI,
  including the final `_FORTIFY_SOURCE=3` definition. Both debug APKs passed
  signature and manifest checks. The worker lacked KVM, so installation and
  launch were **UNVERIFIED**. Compiler flags do not establish runtime coverage.
- **VERIFIED** at `37c47d8` ([Windows CI](https://github.com/Obed0101/tureen/actions/runs/51599663167/job/159485138284)):
  35/35 native tests, app self-tests, the CLI build with the store, plugin
  staging, desktop smoke tests and the update and rollback scenario passed.
- **VERIFIED** on 2026-12-24 in isolated Linux GTK tests: a native file
  chooser and a popup menu reproduced X11/Cairo lock-order inversions without
  linking Tureen. Pasting the path instead of typing it let the chooser
  return the selected file. With this driver change, TSan passed 53/53 tests
  and five of six apps. `desktop` still failed at the popup menu. A separate
  GTK menu reproduced the inversion without keyboard or mouse input. This
  does not establish a false positive. The [hosted run at `7679b43`](https://github.com/Obed0101/tureen/actions/runs/51608382422)
  failed TSan but passed Linux, macOS, Windows, Windows cross and analysis.
- **VERIFIED** on 2026-12-24 on a disposable Linux builder after `7679b43`:
  replacing the GDK interceptor exclusion with `mutex:libgdk-3.so` restored
  visibility of GDK lock events. The remaining rule can hide mutex misuse
  reports matching GDK, not just the observed GLib recursive mutex unlock.
  It does not suppress lock-order inversions. With per-key input restored,
  the separate positive control reported its intentional lock-order cycle
  and exited 66. All 53 TSan tests and six GTK apps passed with zero reports.
  This is not evidence that all system-library locking is correct.
- **VERIFIED** physical line counts from `c1eeaf3` to `37c47d8`: 9,783 to
  9,837 for `runtime/src/core`, `runtime/include` and `runtime/src/js/bridge.js`
  together. Counting `runtime/src` and `runtime/include` without generated
  sources, JS or the marker budget gives 25,540 to 27,835. Both counts use
  `git grep -h '^'` and include comments and blank lines.
- **UNVERIFIED**: the final combined sanitizer and platform matrix, device
  behavior, independent security review and a controlled before/after
  benchmark. Android MTE is **not implemented**.

## Findings during implementation

- WebKitGTK's `webkit_uri_scheme_response_set_http_headers` replaces every
  header, including `Content-Type`. Without adding it back, pages failed to
  load scripts under `nosniff`. The Linux PAL now sets it explicitly.
- WebKitGTK 2.54 keeps `performance.now()` at 1 ms resolution even when the
  page reports `crossOriginIsolated`. The benchmark therefore measures
  sub-millisecond latencies in batches or on the native clock.
- mingw-w64 does not ship `EventToken.h`, which `WebView2.h` includes. A
  small shim in `src/pal/windows/mingw/` covers it for MinGW builds only.
- Vite's client confirms some hot updates up to about 170 ms after the page
  has applied them, so dev loop latency is measured in the page.
- The asset lookup of the packaged runtime received paths with a leading
  `/`; the first packaged self-test hit the watchdog until the lookup
  stripped it.
- Arch Linux ships OpenSSL 4.0. Its `X509_get_subject_name` and
  `X509_get_X509_PUBKEY` return `const` pointers, so the pairing and worker
  TLS code failed to compile there. They now build the certificate name with
  `X509_NAME_new` and hash the DER public key from `i2d_X509_PUBKEY`; time
  and host checks use `X509_cmp_time` and `X509_VERIFY_PARAM_set1_host`.
  The `pairing` and `worker` stages pass on Debian 13 (OpenSSL 3) and the
  AUR source package builds on Arch Linux (OpenSSL 4.0).
- nixpkgs ships qrcodegen only as a static library, while the released CLI
  links `libqrcodegen.so.1`; the Nix flake builds the shared library.
- `tureen cache verify` removes corrupt blobs, so a later offline build
  reports `E_NOT_IN_STORE`; the message now says the runtime is incomplete
  in the store.
- WebView2 drops the bridge on pages served with COOP and COEP, and its CSP
  did not stop `eval`; see [Windows (native)](#windows-native-hosted-runner).
- A WebView2 frame blocked by `frame-src` shows an error page from another
  origin, so the `hello` check uses the `securitypolicyviolation` event
  instead of reading the frame.
- On macOS `/var` is a link to `/private/var`; tests compare canonical
  paths. `self_exe` reads `_NSGetExecutablePath`, and pipe writes set
  `F_SETNOSIGPIPE` so a closed reader does not raise `SIGPIPE`.
- The updater test could see the previous update's staging folder and lock
  while they were being released after the reply. It now waits for both.
