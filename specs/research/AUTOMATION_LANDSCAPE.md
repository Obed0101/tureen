# Agent and Device Automation Landscape

Status: **Research** (snapshot 2026-12-08). Tags: **VERIFIED** (fetched or run
on the research date), **REPORTED** (secondary source or prior knowledge, not
re-fetched), **UNVERIFIED** (could not confirm). Gap types: *impossible* /
*hard* / *not implemented* / *no evidence*.

This document informs [AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md),
[TESTING](../agents/TESTING.md), [INSPECTOR](../devloop/INSPECTOR.md) and
[REMOTE_DEVELOPMENT](../devloop/REMOTE_DEVELOPMENT.md).

## 1. Model Context Protocol (current spec)

VERIFIED from <https://modelcontextprotocol.io/specification/latest> (resolved to 2026-07-28, fetched 2026-12-08); GitHub releases show `2026-07-28` Latest (published 2026-07-28), previous `2025-11-25`.

| Aspect | Current state (spec 2026-07-28) |
|---|---|
| Wire format | JSON-RPC 2.0, UTF-8. **Stateless, self-contained requests**, per-request capability negotiation. Every request carries `_meta.io.modelcontextprotocol/protocolVersion`, `clientInfo`, `clientCapabilities`. Discovery via `server/discover`. No connection-scoped session or `initialize` handshake (older revisions had one; a backward-compat matrix is specified). **Servers no longer initiate JSON-RPC requests**, they only send responses and notifications. Server-needs-input is handled by `input_required` results plus retry (multi round-trip requests) |
| Transports | (1) **stdio**: newline-delimited JSON-RPC on a client-launched subprocess, cancellation via `notifications/cancelled`. (2) **Streamable HTTP**: each message is an HTTP POST to one endpoint; reply is a JSON object or request-scoped SSE stream; metadata mirrored into headers (`MCP-Protocol-Version`, `Mcp-Method`, `Mcp-Param-*`); cancel by closing the stream. Custom transports allowed. Over Unix sockets or TCP, reuse stdio framing |
| Tool schema | `name` (1 to 128 chars, `[A-Za-z0-9_.-]`), `title`, `description`, `icons`, `inputSchema` (JSON Schema, default draft 2020-12, must be an object), `outputSchema`, `annotations` (untrusted unless server is trusted). Results: `content[]` (text, image, audio, resource_link, embedded resource), `structuredContent` (any JSON that matches `outputSchema`), `isError`. `x-mcp-header` on primitive input properties mirrors values into `Mcp-Param-*` headers. Tool list must be deterministic and must not vary per connection (may vary by auth). Tools may return `resultType: input_required` |
| Stateful tools | The spec says state must be passed as explicit handles (e.g. `basket_id`), because there is no protocol session. **Design implication for Tureen:** a "device session" or "app instance" must be an explicit ID in tool arguments. Stateful stdio servers still work, but not via protocol sessions |
| Auth | Optional. HTTP transports **SHOULD** follow it: OAuth 2.1 draft, RFC 9728 Protected Resource Metadata (MUST), RFC 8414 or OIDC discovery, RFC 8707 `resource` parameter (MUST), PKCE, RFC 9207 `iss` validation, Client ID Metadata Documents (SHOULD), Dynamic Client Registration deprecated. Bearer token on every request, never in the query string. **stdio SHOULD NOT use it**, take credentials from the environment |
| Extensions | Tasks (async long-running ops), Skills over MCP, MCP Apps (UI) |
| Security notes | Human in the loop SHOULD be present for tool calls. Servers MUST validate inputs, rate-limit, sanitise outputs |

Tureen implication: built-in MCP server should default to stdio (child process of the CLI) and optionally Streamable HTTP bound to loopback with a bearer token. Do not rely on server-to-client requests or sessions. Offer both `structuredContent` and a text copy for older clients. REPORTED: many deployed clients and SDKs may still speak 2025-11-25, so implement the backward-compat detection.

## 2. Agent-facing automation tools

| Tool | Mechanism | Requirements | Tag / source |
|---|---|---|---|
| microsoft/playwright-mcp (Apache-2.0, 40.8k stars, v0.0.86 2026-11-18) | Reads the page via Playwright's **accessibility tree** (`browser_snapshot`), not pixels. Interaction tools take a `target` that is an element ref from the snapshot, or a selector. `browser_find` greps the snapshot for text or regex and returns only matches with their path, cheaper than a full snapshot. Options: `--snapshot-mode full\|none`, `depth`, scoped `target`, snapshot to file, `--snapshot-boxes` for CSS-pixel bounding boxes, `--caps=vision` adds coordinate mouse tools for elements missing from the tree, `--image-responses omit`. Stdio by default, `--port` for HTTP at `/mcp`, `--allowed-hosts`. README notes MCP is **more token-heavy than CLI+skills** (large tool schemas, verbose trees); "not a security boundary" | Node 20+. Docker image is headless Chromium only | VERIFIED <https://raw.githubusercontent.com/microsoft/playwright-mcp/main/README.md>. The literal `[ref=e12]` YAML syntax is REPORTED from prior knowledge (not shown in the README we fetched) |
| mobile-next/mobile-mcp (Apache-2.0, 11.2k stars) | MCP server over iOS simulators, iOS real devices (USB + trusted), Android emulators and real devices (USB debugging authorised). Reads the **native accessibility tree** first and falls back to screenshots plus coordinate taps. Tools: list devices, install/launch/terminate app, tap/swipe/type, screenshot, record, logs, crash reports, open URL, batching, cloud devices | Xcode CLT (iOS), Android platform-tools (`adb`), Node 20+ | VERIFIED <https://raw.githubusercontent.com/mobile-next/mobile-mcp/main/README.md> |
| Appium 4.0.2 (Apache-2.0, 2026-11-27) | W3C WebDriver server with pluggable drivers: XCUITest (iOS, uses WebDriverAgent), UiAutomator2 (Android), **Mac2** (macOS apps via XCTest; v5+ requires Appium 4), Windows (WinAppDriver-based, REPORTED) | Driver-specific. XCUITest and Mac2 need a Mac with Xcode. UiAutomator2 needs the Android SDK | VERIFIED version and Mac2 summary <https://github.com/appium/appium-mac2-driver>; the rest REPORTED |
| appium/WebDriverAgent | XCTest-based HTTP server that runs on the iOS device and exposes accessibility tree and touch injection. Must be built and signed (needs a Mac + Apple developer account) | Mac for the build, then it can be launched from Linux/Windows via go-ios | REPORTED + go-ios README VERIFIED |
| danielpaulus/go-ios (MIT) | Pure-Go replacement for libimobiledevice stack. Install IPA/.app, launch/stop apps, syslog, port forward, run WDA/XCTests, enable developer mode (`devmode`), auto-mount developer images, Wi-Fi profile. Works on Linux, Windows, macOS. **iOS 17+ needs a tunnel daemon**: `sudo ios tunnel start` (Windows needs `wintun.dll`) | USB (usbmuxd on Linux), developer mode | VERIFIED <https://raw.githubusercontent.com/danielpaulus/go-ios/main/README.md> |
| Genymobile/scrcpy v5.0.1 (Apache-2.0, 157k stars) | Mirrors and controls Android screen (+audio on Android 11+). Needs only USB debugging (or `adb` over TCP/IP), **no root, no app on the device**, Android 5.0+. Linux, Windows, macOS. **No iOS** | adb | VERIFIED <https://raw.githubusercontent.com/Genymobile/scrcpy/master/README.md> |

Takeaway: the pattern that works is "accessibility tree with stable refs + small action set + fall back to screenshots". For a **WebView-based** app Tureen has a structural advantage: it can expose both the DOM/accessibility tree (via the SDK) and native state without WebDriverAgent or UiAutomator, using its own in-app agent bridge. That is an engineering design point, not a proven result.

## 3. Inspection protocols per platform

| Platform | Mechanism | Constraints | Tag / source |
|---|---|---|---|
| Windows WebView2 | Chromium DevTools Protocol. `CoreWebView2.CallDevToolsProtocolMethod(Async)`, `OpenDevToolsWindow`, `--remote-debugging-port=N` via `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` env var or `AdditionalBrowserArguments`, `--auto-open-devtools-for-tabs`. F12 and Ctrl+Shift+I work by default. Edge WebDriver can automate WebView2 | A remote debugging port is a local-code-execution surface; bind to loopback only, random port, debug builds only | VERIFIED F12/OpenDevToolsWindow/auto-open flag/WebDriver link from <https://learn.microsoft.com/en-us/microsoft-edge/webview2/how-to/debug-devtools> (updated 2026-06-12). `--remote-debugging-port` and `CallDevToolsProtocolMethod` REPORTED from prior knowledge |
| Android WebView | `WebView.setWebContentsDebuggingEnabled(true)` (static, app-wide). Then `chrome://inspect` or the CDP via adb forward of the `webview_devtools_remote_<pid>` abstract socket. Not tied to the `debuggable` manifest flag, so guard with `FLAG_DEBUGGABLE` | Needs adb | VERIFIED <https://developer.chrome.com/docs/devtools/remote-debugging/webviews>; the socket name REPORTED |
| macOS and iOS WKWebView | `WKWebView.isInspectable` (macOS 13.3+, iOS 16.4+), **default false**. When true, Safari Web Inspector can attach; must be opted in per web view, gate to debug builds | Safari Web Inspector is a Mac-only client. Protocol is WebKit Remote Inspector, not CDP | VERIFIED availability from Apple docs page; default and semantics are not confirmed from the page text, so REPORTED |
| iOS from non-Apple hosts | `google/ios-webkit-debug-proxy` relays usbmuxd to WebSocket and exposes devices at `localhost:9221`. Works on Linux/macOS/Windows with usbmuxd and libimobiledevice. Newer Chrome DevTools frontends are **incompatible** with Safari's inspector protocol (a Safari-built inspector frontend or Valence is needed). Needs at least one open tab and Web Inspector enabled; troubleshooting notes mention failures on iOS 10+ / 12.2+ resolved by newer proxy versions. Its freshness on iOS 17+ is UNVERIFIED | USB; **Wi-Fi not documented** | VERIFIED README <https://raw.githubusercontent.com/google/ios-webkit-debug-proxy/master/README.md> |
| Linux WebKitGTK | WebKit Web Inspector (`WEBKIT_INSPECTOR_SERVER=host:port` remote inspector, or `webkit_settings_set_enable_developer_extras`), and `WebKitWebDriver` for W3C WebDriver (REPORTED). webkitgtk.org shows 2.54.4 stable (2026-12-02) | Remote inspector server protocol is WebKit's own, not CDP | version VERIFIED; the env var and WebDriver binary are REPORTED |
| tauri-driver v2.2.0 (2026-11-28) | WebDriver proxy. Linux supported, Windows supported (Edge driver), **macOS not supported directly**: "macOS has no WKWebView driver tool available"; alternatives are an embedded WebDriver plugin or CrabNebula's fork requiring a paid key on macOS | | VERIFIED <https://v2.tauri.app/develop/tests/webdriver/> |

Gap classification: "no WKWebView WebDriver on macOS" is **missing implementation** (Apple ships no `WebKitWebDriver` for WKWebView in apps; only Safari's safaridriver), not a physics-level impossibility. An in-app agent bridge (SDK exposing DOM/AX tree over the paired channel) sidesteps it and is **engineering difficulty**, not impossibility. REPORTED for the Apple side.

## 4. Platform constraints

### Android wireless debugging

- Android 11 (API 30)+; pair once via **QR code** (Android Studio) or **pairing code** with `adb pair ipaddr:port`; then `adb connect`. Device stays paired until forgotten. Same Wi-Fi network required. "Always allow on this network" option. VERIFIED <https://developer.android.com/tools/adb> (saved fetch, 2026-12-08).
- Pairing uses a pairing code with SPAKE2-based PAKE; services discovered by mDNS (`_adb-tls-pairing._tcp`, `_adb-tls-connect._tcp`): REPORTED (AOSP docs, not fetched).

### iOS

- Developer Mode (iOS 16+) must be enabled on the device (Settings > Privacy & Security); installing a dev build needs a signed app with a provisioning profile that includes the device UDID (or TestFlight). VERIFIED for Developer Mode and ad hoc profile from <https://docs.expo.dev/get-started/set-up-your-environment/> (2026-12-08).
- `devicectl` is a subcommand of `xcrun` in Xcode 15+, works with iOS 17+ devices, uses the CoreDevice framework. It is **macOS-only (Xcode)**. VERIFIED from search results (Apple docs "interacting with devices using the command line"; Zenn article; Appium node-devicectl).
- **Can iOS builds or installs happen from Linux?**
  - Building and signing an iOS app: **No in practice (missing implementation, tied to Apple tooling).** The toolchain (Xcode, the iOS SDK, `codesign`, `xcodebuild`) is licensed for and runs only on macOS. Cross-building is not supported by Apple (REPORTED). Hence the "remote build workers" concept needs a Mac for iOS.
  - Installing an already-signed IPA to a USB-connected device from Linux: **possible.** go-ios (VERIFIED) and libimobiledevice / pymobiledevice3 (REPORTED) implement the usbmuxd/lockdown/installation_proxy protocols. iOS 17+ requires a tunnel (`sudo ios tunnel start`, VERIFIED).
  - Installing wirelessly from Linux on iOS 17+: **no evidence found** (search "did not turn up a source that directly says" it works or doesn't). Treat as UNVERIFIED. Apple's own wireless path is via Xcode/devicectl on a Mac.
  - Developer certificate signing needs Apple's servers and an account, but a pre-signed IPA can be re-signed on Linux with third-party tools (REPORTED, e.g. zsign; not verified).
- **App Store guidelines for an "Expo Go-like" preview client** (VERIFIED, Apple App Review Guidelines, fetched 2026-12-08; page last-updated date not visible):
  - **2.5.2**: apps "may not download, install, or execute code which introduces or changes features or functionality of the app". Educational exception is narrow.
  - **4.7**: apps may offer "HTML5 and JavaScript mini apps and mini games, streaming games, chatbots, and plug-ins" not in the binary, subject to 4.7.1 to 4.7.5: privacy compliance, content filtering and report/block, IAP rules (3.1) for digital goods; **4.7.2: may not extend or expose native platform APIs to the software without prior Apple permission**; 4.7.3 no sharing of data/permissions with individual software without per-instance consent; 4.7.4 index of software with universal links; 4.7.5 age-rating mechanism.
  - **2.5.6**: apps that browse the web must use WebKit (alternative engines only via EU/Japan entitlement).
  - 2.2: demos and betas belong in TestFlight, not the App Store.
  - Implication: a public App Store "Tureen Go" that loads arbitrary web code and **exposes native APIs through the Tureen bridge** collides with 4.7.2. Options (Tureen analysis, not Apple policy): (a) distribute the preview client via **TestFlight** to developers (Expo's own route per the Expo doc: `eas go` builds Expo Go and installs via TestFlight, VERIFIED), (b) ship per-project **development builds** (ad hoc or developer-signed) that contain the native bridge and only fetch JS/HTML from the dev server in debug mode, (c) reduce the public client to a mini-app host with no native API exposure. Whether Apple would approve a public Expo-Go-like client is **no evidence**. Expo Go's own App Store history is REPORTED only.
  - Mac App Store 2.4.5(iv) also bars downloading additional code that changes functionality (VERIFIED).

### Windows

- WebView2 Runtime is Evergreen, preinstalled on Windows 11, nearly all Windows 10 (VERIFIED, above). Sideloading MSIX needs Developer Mode or a trusted cert; Device Portal exists for HoloLens/Xbox/IoT and desktop Developer Mode (REPORTED, not fetched). `winget` can install MSIX/EXE (REPORTED). The WebView2 runtime can be declared a dependency in an App Installer (`win32dependencies:ExternalDependency`, VERIFIED).

### macOS

- Dev builds run locally without notarization if built on the same machine (no quarantine attribute). Downloaded, quarantined builds hit Gatekeeper and need Developer ID signing and notarization (REPORTED standard behaviour, not fetched today). A CLI that downloads a prebuilt runtime with `curl` avoids the quarantine flag but signing is still advisable (REPORTED).

## 5. Discovery and pairing

| Topic | Notes | Tag |
|---|---|---|
| mDNS / DNS-SD | Standard for LAN discovery (adb uses it, Bonjour, Avahi). Libraries: Rust `mdns-sd` (VERIFIED licence), Apple `NWBrowser`/`dns_sd`, Android `NsdManager`, Windows `DnsServiceBrowse`. Limits: multicast often blocked on guest/corporate Wi-Fi, client isolation, VLANs, WSL2 NAT and containers don't forward multicast, Android needs the multicast lock for some libraries, iOS needs the local-network permission (`NSLocalNetworkUsageDescription`, `NSBonjourServices`) | REPORTED (well-known behaviour; not fetched) |
| adb pairing | Pairing code or QR; one-time; then a TLS-protected connection. Uses SPAKE2 for the PAKE step (REPORTED) | adb doc VERIFIED; SPAKE2 detail REPORTED |
| Expo / Metro pairing | Dev server on LAN, phone scans a QR code that carries the URL; tunnel mode (ngrok-like) for different networks; iOS physical device Expo Go via TestFlight and the same Expo account sign-in (the Expo doc says Expo CLI and Expo Go "must be signed in to the same Expo account") | The sign-in/TestFlight part VERIFIED <https://docs.expo.dev/get-started/set-up-your-environment/>; QR/LAN/tunnel details REPORTED (that page didn't cover them) |
| Overlay networks | Tailscale / WireGuard give routable addresses and mutual device auth, avoid multicast (use MagicDNS names instead of mDNS). Treat as optional transport, don't require. WebRTC data channels give NAT traversal with a signalling server (a "cloud" dependency) | REPORTED |

### Recommended crypto for Tureen pairing (Tureen recommendation, grounded in standards)

| Need | Recommendation | Why / source |
|---|---|---|
| Human-verified pairing with a short code | **PAKE: CPace** (CFRG) or **SPAKE2 (RFC 9382, Informational, Sept 2023)** to turn a 6 to 8 digit code or QR secret into a strong session key, resistant to offline guessing | CPace is still an Internet-Draft: `draft-irtf-cfrg-cpace` (latest -21 dated 2026-04-22, "Awaiting First editor" at RFC Editor, REPORTED via search; check datatracker live). RFC 9382 VERIFIED <https://datatracker.ietf.org/doc/rfc9382/> (the RFC says SPAKE2 was not chosen in the CFRG PAKE competition but is published because it's in use). Prefer CPace for new designs, SPAKE2 if you need an RFC and existing libraries |
| QR-based pairing | Put the **public key fingerprint plus a one-time secret** in the QR code: the camera scan is an authenticated out-of-band channel, so no PAKE is strictly needed; do a Noise handshake pinned to the fingerprint | design note, Tureen analysis |
| Persistent encrypted channel after pairing | **Noise Protocol Framework** (e.g. `Noise_XX_25519_ChaChaPoly_BLAKE2s`, or `IK` once keys are known). Revision 34 (2018) is what noiseprotocol.org publishes; we found no later revision (not proven none exists) | REPORTED <https://noiseprotocol.org/noise_rev34.html> |
| Alternative: stock TLS | **TLS 1.3 with pinned self-signed certificates** (pin the SPKI hash learnt at pairing), mutual TLS with a per-device client key. Pro: every platform has TLS libs, HTTP and WebSocket work out of the box, MCP Streamable HTTP rides on it. Con: certificate handling and platform trust-store quirks (ATS on iOS, network security config on Android) | REPORTED (adb uses TLS after pairing: REPORTED) |
| Libraries | libsodium (ISC, VERIFIED licence) or Monocypher (CC0/BSD, REPORTED) for primitives; BLAKE3 (CC0/Apache-2.0, VERIFIED) for hashing | |
| Avoid | Home-grown handshakes, sending the pairing secret over mDNS TXT records, bearer tokens in URLs (MCP spec also forbids tokens in query strings, VERIFIED) | |

Since MCP over HTTP in the current spec expects OAuth for remote use, a **loopback-only MCP server using stdio or a local bearer token** avoids needing an authorisation server; the pairing channel (Noise/TLS) is Tureen's own and carries Tureen RPC, not MCP.

## Open questions

1. Wireless iOS 17+ install and debugging from a non-Mac host: **no evidence** either way.
2. Whether Apple would accept a public preview client exposing a native bridge: **no evidence**; guideline 4.7.2 is the main risk.
3. Several cells are REPORTED from prior knowledge: WebKitGTK inspector environment variable, WebKitWebDriver, Android `devtools_remote` socket name, adb SPAKE2 detail, Monocypher licence, mDNS multicast limits, Windows Device Portal and `winget`.
