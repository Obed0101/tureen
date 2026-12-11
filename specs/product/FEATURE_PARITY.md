# Feature Parity with Tauri v2

Status: **Research + product decisions** (snapshot 2026-12-08, Tauri 2.13.0).

Tureen must keep what makes Tauri attractive before trying to surpass it.
This matrix lists Tauri v2's core features and all official plugins, with
Tureen's classification:

- **Fundamental** — part of the base contract (P0).
- **Needed-for-1.0** — required for a stable release.
- **Optional** — module or plugin, can ship later.
- **Replaceable-by-better** — keep the job, not the API.
- **n.a.** — Tureen will not provide an equivalent.
- **Platform-dependent** — exposed with explicit support detection.

Classifications are product judgment, not implementation claims. The
"Tureen module" column maps each item to [API_DESIGN](../core/API_DESIGN.md#module-catalog).

## Tureen mapping at a glance

| Tauri feature / plugin | Tureen module or mechanism | Priority |
|---|---|---|
| Windows, lifecycle, events, commands | `app`, `window`, `event`, operation registry | P0 |
| Channels | IPC streams with credit backpressure | P0 |
| Capabilities / permissions / scopes | Same concepts + explainable denials, deny-wins | P0 |
| CSP, asset protocol | Default CSP, `tureen://app` scheme | P0 |
| fs, dialog, clipboard-manager, opener, os, log, process (exit/restart) | `fs`, `dialog`, `clipboard`, `shell.open`, `os`, `log`, `app` | P0–P1 |
| Native menu, tray | `menu`, `tray` | P1 |
| notification, store, http, single-instance, deep-link, window-state | `notification`, `store`, `http`, `app` (single instance), `deeplink`, `window` (state restore) | P1 |
| updater | `updater` with signed manifests and rollback | P1 |
| Bundlers + signing (msi/nsis, app/dmg, deb/rpm/AppImage) | `tureen build --format …`, workers for vendor tools | P0 (one format per OS) → P1 |
| shell (spawn), sidecars | `process` with declared executables and typed args; sidecar protocol | P1 |
| sql | `sql` (SQLite first) | P2 |
| websocket, upload | `websocket`; one cancellable `transfer` API | P2 |
| global-shortcut, autostart, positioner, cli | optional modules | P2 |
| Multi-webview in one window | optional | P3 |
| Mobile: barcode-scanner, biometric, geolocation, haptics, nfc | mobile modules | P2–P3 |
| stronghold | OS credential store module (`secrets`) | P2 |
| persisted-scope | revocable persistent grants in the core policy engine | P1 |
| localhost plugin | n.a. (packaged assets served without a listener) | — |
| Isolation pattern | Replaced by origin-bound capabilities + optional isolated bridge frame, decided after threat review | P2 |
| WebDriver (`tauri-driver`) | Dev bridge + WebDriver adapter; macOS covered by the bridge | P1 |

## Detailed matrix (sourced)

**Classification is for Tureen and is UNVERIFIED product judgment, not an implementation claim.** *Fundamental* = base contract; *needed-for-1.0* = shipping baseline; *optional* = defer without breaking it; *replaceable-by-better* = preserve the job, not the API; *n.a.* = omit the equivalent; *platform-dependent* = expose explicit support and fallbacks.

### Core and release pipeline

Every Tauri entry below is **VERIFIED** against the linked v2 source or documentation; listed limitations are not presumed to apply to every OS.

| Feature | Tauri v2 behavior and boundary | Tureen class |
|---|---|---|
| Windows and lifecycle | Configured and dynamic labeled windows/WebView windows. Mobile multi-window is distinct: Android activity embedding and iOS scenes, Android 12L+/iOS 13+ for the documented feature, with different phone/tablet behavior. [Window API](https://v2.tauri.app/reference/javascript/api/namespacewindow/), [mobile multi-window](https://tauri.app/learn/mobile-multiwindow/). | **Fundamental** for one window and lifecycle; **platform-dependent** for additional mobile windows. |
| Multiple WebViews inside one window | `Window::add_child` embeds independently placed/sized WebViews; desktop-only and behind `unstable` in **2.13.0**. Not the same feature as multiple windows. [Tagged Rust API](https://docs.rs/tauri/2.13.0/tauri/window/struct.Window.html#method.add_child). | **Optional** |
| Decorations, custom title bars, transparency | Desktop options for decorations and custom chrome; transparency varies by platform. The old `macOSPrivateApi` config switch is documented as a no-op from **2.12.1**; don’t reuse v1-era instructions without checking the specific effect and distribution target. [Window customization](https://v2.tauri.app/learn/window-customization/), [config reference](https://v2.tauri.app/reference/config/#macosprivateapi). | **Needed-for-1.0** for decorations; **platform-dependent** for transparency and effects. |
| Tray | Desktop icon/menu and event APIs; Linux does not emit the documented tray click event even when a context menu is shown. [Tray guide](https://v2.tauri.app/learn/system-tray/). | **Needed-for-1.0** on desktop. |
| Native menu | Menus, context menus, accelerators, and OS-specific roles; app menu bar on macOS, window menus on Windows/Linux. [Menu guide](https://v2.tauri.app/learn/window-menu/), [Menu API](https://v2.tauri.app/reference/javascript/api/namespacemenu/). | **Needed-for-1.0** on desktop. |
| Events | Bidirectional notifications; JSON payloads, not a typed bulk transport. [Events guide](https://v2.tauri.app/develop/calling-frontend/). | **Fundamental** |
| Commands | JS `invoke` to registered native commands, with results, errors, async handlers and raw request/response options. [Commands guide](https://v2.tauri.app/develop/calling-rust/). | **Fundamental** |
| Channels | Ordered native→JS streaming; distinguish JSON payloads, raw payloads and command completion. [2.13.0 source](https://raw.githubusercontent.com/tauri-apps/tauri/tauri-v2.13.0/crates/tauri/src/ipc/channel.rs). | **Fundamental** |
| Capabilities, permissions, scopes | Capabilities associate permissions with window/WebView labels and optionally remote origins and platforms; permissions allow/deny commands; scopes constrain resources/arguments where implemented by the command or plugin. Overlapping capabilities can merge permissions. [Capabilities](https://v2.tauri.app/security/capabilities/), [permissions](https://v2.tauri.app/security/permissions/), [scopes](https://v2.tauri.app/security/scope/). | **Fundamental** |
| CSP | Configurable application CSP with build-time handling of bundled assets; distinct from native command authorization. [CSP](https://v2.tauri.app/security/csp/). | **Fundamental** |
| Isolation pattern | Optional sandboxed iframe intercepts IPC before native dispatch and wraps messages with AES-GCM. Distinct from capabilities or a generic “isolated renderer” guarantee. [Isolation pattern](https://v2.tauri.app/concept/inter-process-communication/isolation/). | **Replaceable-by-better**: require the trust boundary and threat model, not iframe compatibility. |
| Asset protocol | Opt-in scoped delivery of local files to a WebView. **2.13** adds Linux `asset://` audio/video via a GStreamer plugin; AppImage bundling of that plugin depends on the media-framework option. [Asset scope](https://v2.tauri.app/security/asset-protocol/), [2.13 release](https://v2.tauri.app/blog/tauri-2.13/). | **Needed-for-1.0** |
| Sidecars | `externalBin` bundles target-specific executables; the shell plugin provides scoped desktop launch. Mobile Shell exposes URL opening, not desktop-style subprocess parity. [Sidecars](https://v2.tauri.app/develop/sidecar/), [shell manifest](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/shell/Cargo.toml). | **Platform-dependent** |
| Resources | Bundles additional files and resolves their resource paths independently of frontend assets. [Resource guide](https://v2.tauri.app/develop/resources/). | **Needed-for-1.0** |
| Windows bundles | WiX `.msi`, NSIS setup `.exe`; installer controls deployment of WebView2. Store distribution has [separate guidance](https://v2.tauri.app/distribute/microsoft-store/). [Installer guide](https://v2.tauri.app/distribute/windows-installer/). | **Needed-for-1.0**: at least one supported installer; both for format parity. |
| macOS bundles | `.app` bundle and `.dmg`; App Store workflow is separate from direct distribution. [App bundle](https://v2.tauri.app/distribute/macos-application-bundle/), [DMG](https://v2.tauri.app/distribute/dmg/), [App Store](https://v2.tauri.app/distribute/app-store/). | **Needed-for-1.0** |
| Linux bundles | `.deb`, `.rpm`, `.AppImage`; CLI **2.13.0** adds a `pacman` target emitting an AUR-ready `.tar.gz` with `PKGBUILD` and `.SRCINFO`, not a synonym for Flathub or Snapcraft. Those are separate [distribution recipes](https://v2.tauri.app/distribute/). [CLI 2.13.0](https://github.com/tauri-apps/tauri/releases/tag/tauri-cli-v2.13.0). | **Needed-for-1.0** for a documented package/baseline; **optional** for every Linux format. |
| iOS and Android bundles | iOS `.ipa` export for distribution; Android `.aab` for Play and `.apk` for testing or direct distribution. [App Store](https://v2.tauri.app/distribute/app-store/), [Google Play](https://v2.tauri.app/distribute/google-play/). | **Needed-for-1.0** if mobile is advertised as production-ready. |
| Code signing and notarization | Windows signing, Apple code signing and macOS notarization, iOS signing/provisioning, Android signing, and Linux package-specific signing guidance. Notarization and updater signing serve different purposes. [Windows](https://v2.tauri.app/distribute/sign/windows/), [macOS](https://v2.tauri.app/distribute/sign/macos/), [iOS](https://v2.tauri.app/distribute/sign/ios/), [Android](https://v2.tauri.app/distribute/sign/android/), [Linux](https://v2.tauri.app/distribute/sign/linux/). | **Needed-for-1.0** workflows; actual requirements **platform-dependent**. |
| Signed updater | Official desktop plugin verifies update artifacts using a configured public key. Supports static metadata or a dynamic endpoint. Normal v2 artifacts include signed Windows installer, macOS `.app.tar.gz`, or Linux AppImage; no mobile plugin support. [Updater v2](https://v2.tauri.app/plugin/updater/), [support manifest](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/updater/Cargo.toml). | **Needed-for-1.0** for supported direct-distribution desktop formats; **n.a.** as a copy of the desktop updater on mobile. |
| Deep links | Official plugin supports all five OSes with platform-specific registration and activation. macOS/iOS/Android registration must be configured, not done dynamically. [Guide](https://v2.tauri.app/plugin/deep-link/), [manifest](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/deep-link/Cargo.toml). | **Needed-for-1.0** |
| Single instance | Official desktop plugin can forward activation arguments to the existing process; not a mobile plugin. [Single Instance](https://v2.tauri.app/plugin/single-instance/). | **Needed-for-1.0** on desktop. |

### All 30 official `plugins-workspace` plugins

**VERIFIED inventory:** [v2 plugin directory](https://github.com/tauri-apps/plugins-workspace/tree/v2/plugins), [official feature catalog](https://v2.tauri.app/plugin/). The support cells below follow each crate’s **own manifest**, not the workspace README’s coarse `✓/?` table. Versions are manifest versions observed on the `v2` branch, not assertions that every package was published at that version on the same day. **F** = declared full; **P** = declared partial; **—** = declared unsupported. “Full” is the project’s label, not an assertion of identical behavior across OSes.

| Plugin — source/version | Purpose | Win / macOS / Linux | iOS / Android | Tureen class — UNVERIFIED |
|---|---|---|---|---|
| [autostart 2.7.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/autostart/Cargo.toml) | Launch at login/startup | F/F/F | —/— | Optional |
| [barcode-scanner 2.5.3](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/barcode-scanner/Cargo.toml) | Camera scanning of QR codes and other barcodes | —/—/— | F/F | Optional |
| [biometric 2.5.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/biometric/Cargo.toml) | Native biometric authentication prompt | —/F/— | F/F | Platform-dependent |
| [cli 2.5.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/cli/Cargo.toml) | Parse **the packaged app’s** command-line arguments, not framework CLI tooling | F/F/F | —/— | Optional |
| [clipboard-manager 2.5.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/clipboard-manager/Cargo.toml) | Native clipboard; mobile declares plain text only | F/F/F | P/P | Needed-for-1.0 |
| [deep-link 2.6.3](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/deep-link/Cargo.toml) | URL registration and activation; partial platforms require config-time registration | F/P/F | P/P | Needed-for-1.0 |
| [dialog 2.9.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/dialog/Cargo.toml) | Native file and message dialogs; no mobile folder picker declared | F/F/F | P/P | Needed-for-1.0 |
| [fs 2.8.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/fs/Cargo.toml) | Scoped filesystem APIs; mobile defaults to app-local access | F/F/F | P/P | Fundamental |
| [geolocation 2.5.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/geolocation/Cargo.toml) | Native position fixes and tracking | —/—/— | F/F | Platform-dependent |
| [global-shortcut 2.4.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/global-shortcut/Cargo.toml) | OS-wide keyboard shortcuts; the [underlying Linux implementation](https://github.com/tauri-apps/global-hotkey) documents X11 only despite the crate’s Linux F | F/F/F | —/— | Platform-dependent |
| [haptics 2.4.2](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/haptics/Cargo.toml) | Native vibration and tactile feedback | —/—/— | F/F | Optional |
| [http 2.10.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/http/Cargo.toml) | Scoped native HTTP client behind a JS fetch-like API | F/F/F | F/F | Needed-for-1.0 |
| [localhost 2.3.2](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/localhost/Cargo.toml) | Serve production frontend assets over a local HTTP listener | F/F/F | —/— | n.a.; default to packaged assets without a listener |
| [log 2.10.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/log/Cargo.toml) | Configurable application logging | F/F/F | F/F | Fundamental |
| [nfc 2.3.6](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/nfc/Cargo.toml) | Native NFC tag I/O | —/—/— | F/F | Optional |
| [notification 2.8.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/notification/Cargo.toml) | OS notifications; Windows has an installed-app caveat. Not a promise of remote push parity | F/F/F | F/F | Needed-for-1.0 for local notifications |
| [opener 2.7.3](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/opener/Cargo.toml) | Open external files/URLs; mobile manifest limits support to URL opening | F/F/F | P/P | Needed-for-1.0 |
| [os 2.4.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/os/Cargo.toml) | Read platform and OS metadata | F/F/F | F/F | Fundamental |
| [persisted-scope 2.4.3](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/persisted-scope/Cargo.toml) | Persist runtime filesystem scope changes | F/F/F | F/F | Replaceable-by-better: revocable persistent grants |
| [positioner 2.4.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/positioner/Cargo.toml) | Place windows at common screen/tray positions | F/F/F | —/— | Optional |
| [process 2.4.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/process/Cargo.toml) | Exit/restart the desktop app process; not child spawning | F/F/F | —/— | Needed-for-1.0 on desktop |
| [shell 2.6.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/shell/Cargo.toml) | Spawn/control scoped subprocesses on desktop; mobile URL opening only | F/F/F | P/P | Replaceable-by-better: declared executables and typed arguments rather than a generic shell |
| [single-instance 2.5.5](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/single-instance/Cargo.toml) | Enforce one desktop instance and forward activation | F/F/F | —/— | Needed-for-1.0 |
| [sql 2.7.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/sql/Cargo.toml) | SQLx database integration; selectable engines | F/F/F | F/F | Optional; first-party SQLite before remote database parity |
| [store 2.5.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/store/Cargo.toml) | Persistent key/value settings | F/F/F | F/F | Needed-for-1.0 |
| [stronghold 2.4.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/stronghold/Cargo.toml) | Encrypted vault for secrets | F/F/F | F/F | Replaceable-by-better for credential storage; an OS credential store need not emulate a portable vault |
| [updater 2.14.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/updater/Cargo.toml) | Signature-verified desktop app updates | F/F/F | —/— | Needed-for-1.0 |
| [upload 2.5.0](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/upload/Cargo.toml) | File transfer over HTTP, including upload/download APIs | F/F/F | F/F | Replaceable-by-better: one cancellable transfer API with progress |
| [websocket 2.5.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/websocket/Cargo.toml) | Native WebSocket client exposed to JS | F/F/F | F/F | Optional |
| [window-state 2.5.1](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/window-state/Cargo.toml) | Persist and restore desktop geometry and window state | F/F/F | —/— | Needed-for-1.0 on desktop |

### What is impossible, difficult, missing, or simply unknown?

| Distinction | Consequence for Tureen |
|---|---|
| **Technical constraint under the chosen architecture** | **VERIFIED:** A host that delegates rendering to different installed engines does not control their feature sets or versions. TS bindings cannot make unsupported browser features appear in those engines. The choices are to narrow the supported matrix, provide a fallback or native implementation, or ship a different engine. [WebView versions](https://v2.tauri.app/reference/webview-versions/), [Tauri CEF alternative and trade-offs](https://v3.tauri.app/develop/cef/). |
| **Engineering difficulty, not impossibility** | **VERIFIED:** Readest’s [CEF release](https://github.com/readest/readest/releases/tag/v0.12.8), WebdriverIO’s [embedded macOS testing route](https://v2.tauri.app/develop/tests/webdriver/), and Tauri’s [mobile extension tooling](https://v2.tauri.app/develop/plugins/develop-mobile/) demonstrate paths around renderer, testing, and platform-API gaps. Each path has a distinct integration and maintenance cost; none makes the original path equivalent. |
| **Missing or limited implementation in the compared version** | **VERIFIED:** Direct macOS `tauri-driver`, desktop Shell subprocess parity on mobile, a stable-v2 bundled CEF runtime, and supported same-window multi-WebView on mobile are not supplied by the cited interfaces. Some immediately adjacent jobs *are* implemented: embedded desktop WebDriver, mobile URL opening, v3 alpha CEF, and separate mobile windows/scenes. [WebDriver](https://v2.tauri.app/develop/tests/webdriver/), [Shell](https://raw.githubusercontent.com/tauri-apps/plugins-workspace/v2/plugins/shell/Cargo.toml), [CEF](https://v3.tauri.app/develop/cef/), [child WebViews](https://docs.rs/tauri/2.13.0/tauri/window/struct.Window.html#method.add_child), [mobile windows](https://tauri.app/learn/mobile-multiwindow/). |
| **Missing evidence** | **UNVERIFIED:** This research does not establish a Tauri-wide cold-build median, Tauri-only Cargo-home footprint, Linux failure rate, representative market share, or Tureen performance advantage. The [22 GB discussion](https://github.com/orgs/tauri-apps/discussions/13179), [Cargo Home docs](https://doc.rust-lang.org/cargo/guide/cargo-home.html), and [one-machine benchmark](https://wolinski.com/blog/tauri-vs-electron-ipc-memory.html) answer narrower questions. |

## Migration

Goal: an existing Tauri v2 frontend runs on Tureen with as few changes as
reasonably possible. Full compatibility is **not** promised; the backend
architecture differs (no app-specific Rust code in the default path).

| Piece | Approach |
|---|---|
| `@tauri-apps/api` imports | `@tureen/compat-tauri` re-exports Tauri-shaped functions (`invoke`, `listen`, `emit`, `window`, `path`, plugin JS APIs for fs/dialog/clipboard/opener/os/store/notification/http) mapped to Tureen operations. Unsupported calls throw `E_UNSUPPORTED` with a migration hint |
| Custom `#[tauri::command]` Rust code | Three options: rewrite in TS against official modules (most apps); keep as a Rust native plugin exporting the Tureen C ABI; or run as a sidecar |
| `tauri.conf.json` | `tureen migrate` converts windows, bundle metadata, CSP, identifiers, icons and dev/build commands to `tureen.json` |
| Capabilities (`src-tauri/capabilities/*.json`) | Converted to Tureen capabilities; permissions without an equivalent are listed in the report |
| Plugins | Official plugins map to Tureen modules where an equivalent exists; others are reported |
| Electron apps | `tureen migrate --from electron` analyzes `ipcMain`/`ipcRenderer`, `BrowserWindow`, `dialog`, `shell`, `Menu` usage and Node API usage in the renderer, and reports what maps, what needs a sidecar (Node main process code), and what is unsupported |

`tureen migrate` always produces a report (Markdown + JSON) listing: mapped
items, manual steps, unsupported APIs with file/line references, and
WebView-engine compatibility warnings. It never edits source files without
`--write`.

Status: `--report` inventories commands, plugins, capabilities, events and
imports with a mapping status per item; `--stubs` generates operation
definitions and C++ skeletons for custom commands; a set of named imports is
rewritten to local functions over `@tureen/api`
([migrating guide](../../docs/guides/migrating.md#port-report-and-operation-stubs),
[agent skill](../../skills/tureen-port-from-tauri/SKILL.md)).
`@tureen/compat-tauri` and loading native plugins or sidecars are **not
implemented**.
