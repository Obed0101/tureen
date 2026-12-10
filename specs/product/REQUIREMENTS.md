# Requirements

Status: **Draft** (Phase 0). Priorities: **P0** = MVP, **P1** = required for
1.0, **P2** = after 1.0 or optional module, **P3** = exploratory. IDs are
stable; deleted requirements keep their ID with status *withdrawn*.

Each requirement names how it is verified: **T** test, **B** benchmark,
**R** review, **A** audit.

## Runtime (RT)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| RT-1 | Use the system WebView: WKWebView (macOS, iOS), WebView2 (Windows), WebKitGTK (Linux), Android System WebView | P0 | T |
| RT-2 | Ship as prebuilt runtime binaries per target and profile; conventional apps require no native compiler | P0 | T |
| RT-3 | Multiple windows with standard window operations | P0 | T |
| RT-4 | Serve packaged assets through a custom scheme without any listening socket | P0 | T |
| RT-5 | IPC without localhost HTTP/WebSocket; JSON calls, events, binary streams, cancellation, backpressure ([IPC](../core/IPC.md)) | P0 | T, B |
| RT-6 | Startup to first paint and idle memory measured against Tauri on the same app | P0 | B |
| RT-7 | Module profiles (`minimal`, `standard`, `full`) and custom profiles | P1 | T |
| RT-8 | Native plugins via a versioned C ABI ([PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md)) | P1 | T |
| RT-9 | Sidecar processes with declared executables and typed arguments | P1 | T |
| RT-10 | Android and iOS runtimes | P1 | T |
| RT-11 | Feature detection API (`os.supports`) for platform-dependent features | P0 | T |
| RT-12 | Crash reporting hooks (local only by default) | P2 | T |

## Security (SEC)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| SEC-1 | Capabilities bound to windows and origins; permissions and scopes ([SECURITY_MODEL](../security/SECURITY_MODEL.md)) | P0 | T |
| SEC-2 | Origin taken from engine metadata, never from the message | P0 | T, R |
| SEC-3 | Explainable denials in dev; stable codes in release | P0 | T |
| SEC-4 | Default CSP and navigation control | P0 | T |
| SEC-5 | Path canonicalization and scope matching resistant to traversal and symlinks | P0 | T, A |
| SEC-6 | No generic shell; allowlisted executables only | P1 | T |
| SEC-7 | Signed runtime manifests and verified downloads | P0 | T |
| SEC-8 | Signed updates with downgrade protection and rollback | P1 | T |
| SEC-9 | Release builds contain no dev bridge, listeners, MCP or pairing code, verified in CI ([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#release-verification)) | P0 | T |
| SEC-10 | Fuzzing of every parser exposed to untrusted input | P0 | T |
| SEC-11 | External audit before 1.0 | P1 | A |

## Build and distribution (BLD)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| BLD-1 | `tureen build` = Vite build + asset pack + runtime copy + metadata + signing | P0 | T |
| BLD-2 | Global content-addressed store with GC and a size budget ([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md)) | P0 | T, B |
| BLD-3 | `tureen.lock` pins runtime, modules and plugins by hash | P0 | T |
| BLD-4 | One package format per desktop OS in the MVP (`.app`/`.dmg`, `.msi` or `.exe`, AppImage or `.deb`) | P0 | T |
| BLD-5 | Remaining formats (MSIX, `.rpm`, Flatpak, `.apk`/`.aab`, `.ipa`) | P1 | T |
| BLD-6 | Cross-packaging desktop targets from any host where signing permits | P1 | T |
| BLD-7 | SBOM (CycloneDX and SPDX) for runtimes and apps | P1 | T |
| BLD-8 | Reproducible asset packs (same input → same hash) | P1 | T |

## Developer experience (DX)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| DX-1 | `npm create tureen` scaffolds a working app with Vite and TS | P0 | T |
| DX-2 | `tureen dev` with local live reload under 500 ms p95 for CSS | P0 | B |
| DX-3 | Every command supports `--json`; long commands support NDJSON event streams ([DEVELOPER_EXPERIENCE](DEVELOPER_EXPERIENCE.md#cli)) | P0 | T |
| DX-4 | Stable error codes with actionable messages and documentation links | P0 | T, R |
| DX-5 | `tureen doctor` diagnoses environment, WebView versions and config risks | P0 | T |
| DX-6 | Typed TS SDK generated from the operation registry | P0 | T |
| DX-7 | `tureen migrate` from Tauri v2 and Electron with a report ([FEATURE_PARITY](FEATURE_PARITY.md#migration)) | P1 | T |
| DX-8 | WebView compatibility checks for the declared target matrix | P1 | T |
| DX-9 | Offline operation once runtimes are in the store | P0 | T |

## Development ecosystem (DEV)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| DEV-1 | Device discovery (USB, mDNS, manual address) without scanning networks ([REMOTE_DEVELOPMENT](../devloop/REMOTE_DEVELOPMENT.md)) | P1 | T |
| DEV-2 | Pairing by QR or USB (code pairing with a standard PAKE once an implementation exists); TLS 1.3 channel with mutual authentication and pinned keys ([ADR 0006](../decisions/0006-pairing-channel.md)) | P1 | T, A |
| DEV-3 | Install dev builds on paired devices; Android from any host, iOS via macOS tooling | P1 | T |
| DEV-4 | Multi-device live reload with five explicit update levels ([LIVE_RELOAD](../devloop/LIVE_RELOAD.md)) | P1 | T, B |
| DEV-5 | Preview runtime with profiles | P2 | T |
| DEV-6 | Remote build workers over SSH or paired channel | P1 | T |
| DEV-7 | Inspector: DOM/AX tree, console, network, IPC trace, permission decisions ([INSPECTOR](../devloop/INSPECTOR.md)) | P1 | T |
| DEV-8 | Roles and audit log for every remote capability | P1 | T, A |

## Agents and testing (AGT)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| AGT-1 | Built-in MCP server (`tureen mcp serve --stdio`) generated from the operation registry ([AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md)) | P0 | T |
| AGT-2 | Accessibility snapshots with stable element refs | P0 | T |
| AGT-3 | Actions by ref, selector, role/name; screenshots as fallback | P0 | T |
| AGT-4 | Structured logs, console, IPC and permission events per session | P0 | T |
| AGT-5 | Test runner with automatic evidence bundles ([TESTING](../agents/TESTING.md)) | P1 | T |
| AGT-6 | Record and replay of sessions | P2 | T |
| AGT-7 | Visual regression across engines | P2 | T |
| AGT-8 | Checkpoints and restore of app state | P2 | T |
| AGT-9 | Device locks for concurrent agents | P1 | T |
| AGT-10 | WebDriver adapter for existing test suites | P2 | T |

## Non-functional (NF)

| ID | Requirement | Pri | Verify |
|---|---|---|---|
| NF-1 | First-party native code for core + bridge targeted under 10k lines | P1 | R |
| NF-2 | `tureen` CLI single binary; daemon on demand, exits when idle | P0 | T |
| NF-3 | Idle CLI/daemon memory under 30 MB | P1 | B |
| NF-4 | Documentation generated from the registry stays in sync (CI check) | P0 | T |
| NF-5 | Supported OS versions declared in [TARGET_MATRIX](TARGET_MATRIX.md) | P0 | R |
| NF-6 | Accessibility of the inspector and generated UIs (WCAG 2.2 AA) | P2 | R |
