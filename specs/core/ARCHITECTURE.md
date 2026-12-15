# Tureen Architecture

Status: **Draft** (Phase 0). Nothing described here is implemented. Statements
about performance are design goals until the benchmark suite proves them.

This document covers the whole system: the production runtime (Part I) and the
development ecosystem (Part II). Detailed specifications are linked from each
section.

---

## Design principles

1. **The app is data; the runtime is a prebuilt host.** A Tureen application is
   a signed archive of web assets plus a manifest. The native executable is a
   prebuilt, verified runtime selected by target and module set. Building an
   app is packaging, not compiling.
2. **No toolchain for conventional apps.** A frontend developer needs Node (or
   Bun/Deno) for their frontend tooling and the `tureen` CLI. Nothing else.
   Zig, C, C++, Rust, Xcode and MSVC are only needed for custom native code or
   for platform signing steps that the OS vendor mandates.
3. **Pay for what you use.** The minimal runtime contains windowing, the
   WebView, IPC, permissions and asset serving. Everything else is an optional
   module.
4. **Production is not development.** Dev bridges, inspectors, MCP servers,
   listeners and pairing material do not exist in release runtimes. This is
   enforced at compile time and verified in CI.
5. **Deny by default.** No native capability is reachable from a WebView unless
   the app manifest grants it for that window and origin.
6. **One source of truth.** Native operations, the CLI, the MCP server and the
   TypeScript SDK are generated from the same operation definitions.
7. **Prove it.** Every claim of superiority is backed by the reproducible
   benchmark suite, including the categories where Tureen loses.

---

## Part I — Production runtime

### Layer model

```mermaid
flowchart TB
  FE["Frontend<br/>React · Vue · Svelte · Solid · plain HTML/TS"]
  SDK["@tureen/api<br/>typed commands · events · streams · errors"]
  subgraph RT["Tureen runtime (single native executable)"]
    BR["Bridge<br/>framing · dispatch · backpressure · cancellation"]
    SEC["Policy engine<br/>capabilities · scopes · origin checks"]
    CORE["Core<br/>lifecycle · windows · event loop · task pool · resources"]
    MOD["Optional modules<br/>fs · dialog · clipboard · tray · shell · http · sql · updater …"]
    PAL["Platform abstraction (C ABI)"]
  end
  MAC["macOS / iOS<br/>Cocoa · UIKit · WKWebView"]
  WIN["Windows<br/>Win32 · WebView2"]
  LNX["Linux<br/>GTK · WebKitGTK"]
  AND["Android<br/>Activity · android.webkit.WebView"]
  FE --> SDK --> BR --> SEC --> CORE
  CORE --> MOD
  CORE --> PAL
  MOD --> PAL
  PAL --> MAC & WIN & LNX & AND
```

| Layer | Responsibility | Language (proposed, see [LANGUAGE_EVALUATION](LANGUAGE_EVALUATION.md)) |
|---|---|---|
| Frontend | The developer's app | Any web stack |
| `@tureen/api` | Typed wrappers, error types, stream helpers. No business logic; never the security boundary | TypeScript, generated from operation definitions |
| Bridge | Message framing, request/response correlation, events, streams, cancellation, limits | Core language |
| Policy engine | Authorizes every call before dispatch | Core language |
| Core | App lifecycle, window registry, main-thread event loop integration, task pool, timers, resource store | Core language |
| Modules | Native APIs grouped by capability | Core language; C ABI for third-party |
| Platform abstraction | Small, stable internal C ABI per OS | Core language plus thin Objective-C / C / Java (Android) shims |

### Process model

- One native process per application. The WebView engine adds its own
  processes (WebKit: WebContent + Networking; WebView2: browser, renderer, GPU,
  utility). Tureen cannot remove them and benchmarks count them.
- On Linux, when no DRM render node (`/dev/dri/renderD*`) is readable and
  writable, OpenGL can only run in Mesa's software rasterizer. The GTK PAL
  then sets WebKit's hardware acceleration policy to `NEVER` and, on X11,
  WebKit's `WEBKIT_DISABLE_DMABUF_RENDERER=1` (a value the user set is
  kept). WebGL keeps working. With a render node, WebKit's defaults apply.
  After each page load the UI process returns unused `malloc` heap to the
  system (glibc `malloc_trim`). **VERIFIED** on one GPU-less Linux builder
  under Xvfb: idle process-tree PSS of `hello` fell from 267,209.5 to
  164,270 KiB ([development note](../../benchmarks/results/2026-12-11-linux-idle-memory-dev.md),
  not a protocol run). **UNVERIFIED** with a GPU and on Wayland.
- The UI event loop runs on the main thread as every platform requires. Native
  work runs on a bounded task pool; results are marshalled back to the main
  thread only when they touch UI objects.
- No embedded JavaScript engine in the native process. Application logic that
  must run outside the WebView uses one of: official modules, a native plugin,
  or a sidecar process (any language) speaking the Tureen sidecar protocol over
  stdio. An optional lightweight JS backend module is listed as research, not
  a commitment (see [PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#sidecars)).

### Application package

```text
my-app (executable)            ← prebuilt runtime for the target
└── appended or adjacent payload
    ├── manifest.json          ← id, version, windows, capabilities, CSP, modules
    ├── assets.pack            ← content-addressed, compressed frontend assets
    └── signature              ← hash of manifest + assets, signed at build time
```

- On macOS and iOS the payload lives in `Contents/Resources` of the `.app`
  bundle because code signing seals the bundle. On Windows and Linux it can be
  appended to the executable (single-file apps) or placed next to it.
- Assets are served through a custom scheme (`tureen://app/…` or the
  platform-preferred equivalent), never through a localhost HTTP server.
- The runtime verifies the payload hash at startup before loading any asset.

Details: [RUNTIME_DISTRIBUTION](RUNTIME_DISTRIBUTION.md).

### Module selection

Unused native code must not ship. Three mechanisms are evaluated in Phase 1
(experiment E4) and the cheapest one that keeps the minimal runtime under the
size target wins:

| Mechanism | How | Toolchain needed | Trade-off |
|---|---|---|---|
| Profiles | Prebuilt runtimes for `minimal`, `standard`, `full` | None | Apps may carry some unused modules |
| Link kit | Prebuilt object archives per module, linked at `tureen build` by a downloaded linker | ~linker only, cached once globally | Exact module set; one global download |
| Loadable modules | Core + module shared libraries loaded at startup | None | Multiple files, per-file signing, slower startup |

Decision ([ADR 0007](../decisions/0007-module-selection.md), from E4):
**profiles** for built-in modules, **loadable shared libraries** for
third-party plugins, **no link kit in 0.x**. In the C++ prototype the six
`standard` modules added 4 KiB xz to the profile; an exact module set saved
at most 1 KiB.

### IPC

Native, message-based, no HTTP or WebSocket in production. JSON for small
structured messages (WebViews parse JSON natively and fast), raw bytes through
the custom scheme for binary data and streams, credit-based backpressure,
cancellation wired to `AbortSignal`. Full design: [IPC](IPC.md).

### Security

Capabilities granted per window and origin, scopes for paths, URLs and
commands, validated arguments, CSP, navigation control, signed payloads and
updates. Full design: [SECURITY_MODEL](../security/SECURITY_MODEL.md).

### Platform abstraction

The internal platform interface is a C ABI with opaque handles:

```c
typedef struct tureen_window tureen_window;
tureen_status tureen_pal_window_create(const tureen_window_desc *desc, tureen_window **out);
tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len);
tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *msg, size_t len);
tureen_status tureen_pal_scheme_register(const char *scheme, tureen_scheme_handler handler, void *ctx);
```

- A common interface covers what all engines support. Platform-only features
  (vibrancy on macOS, Mica on Windows, WebView2 shared buffers) are exposed as
  explicit platform extensions with capability detection, not hidden behind
  lowest-common-denominator APIs.
- Each operation reports `TUREEN_UNSUPPORTED` when a platform cannot provide it.
  Nothing silently succeeds.

### Native surfaces (experimental first slice)

An optional `surface` module presents runtime-owned native layers inside a
window below the single WebView document layer, so an app-rendered preview
can appear in a DOM-sized rectangle while DOM chrome and input stay in the
WebView. The page controls placement and lifecycle through ordinary
`surface.*` operations; trusted native producers supply frames through a
separate frame data plane, and sidecar producers connect through the
sidecar-first extensions binary plane rather than a second protocol. The core
manager, PAL interface, operations, fake-PAL tests, dev tooling metadata
contract and SDK DOM helper are implemented as an experimental,
presentation-only slice; **no app can supply its own frames until producer
integration**. S0a failed the public-API transparency gate on macOS 27.0.1,
so macOS returns `E_UNSUPPORTED`; Linux/Windows wait on S0b/S0c. Details,
gates, API and phased plan are in [NATIVE_SURFACES](NATIVE_SURFACES.md) and
[ADR 0017](../decisions/0017-native-surface-presentation.md). WebGL2 and
WebCodecs inside the WebView remain the baseline.

---

## Part II — Development ecosystem

### Components and their shape

Every development component is a mode of **one CLI binary** or a library inside
the **dev runtime**. Nothing runs permanently.

| Component (provisional name) | Shape | Runs when |
|---|---|---|
| Tureen CLI | Single native executable `tureen` | Invoked |
| Session daemon | `tureen` in daemon mode, started on demand, exits after idle timeout (default 10 min) | Any dev, device, inspect or MCP command is active |
| Tureen Live | Daemon feature + Vite plugin `@tureen/vite` | `tureen dev` |
| Tureen Connect | Daemon feature (discovery, pairing, transport) | Devices or workers used |
| Tureen Inspector | Daemon feature + dev bridge module; optional web UI served to the developer's browser on loopback | `tureen inspect` |
| Tureen MCP | `tureen mcp serve --stdio`, a thin adapter over the daemon | An agent client launches it |
| Tureen Test | CLI feature using the same actions as MCP | `tureen test` |
| Tureen Build workers | `tureen worker` mode of the same binary on remote hosts | Explicitly started or reached over SSH |
| Tureen Preview | The dev runtime packaged as an installable app with a module profile | Installed by the developer |
| Tureen Studio | Deferred; optional web UI on top of the daemon API | Not in scope before 1.0 |

### Dev runtime vs release runtime

| | Dev runtime | Release runtime |
|---|---|---|
| Modules | Profile + dev bridge | Exactly what the manifest needs |
| Asset source | Dev server via authenticated tunnel or loopback proxy | Signed local payload |
| Inspector / automation | Dev bridge, enabled | Not compiled in |
| Listeners | Loopback only, token protected | None |
| Distribution | Shared global cache, one per target/version | Copied into each app |

Both are built from the same source with a compile-time switch. CI verifies
that release runtimes contain no dev-bridge symbols, strings or listeners
([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#release-verification)).

### Operation registry: one source of truth

```mermaid
flowchart LR
  DEF["Operation definitions<br/>(name, params schema, result schema,<br/>permissions, platforms, fidelity)"]
  DEF --> TS["@tureen/api types"]
  DEF --> CLI["CLI flags + --json output"]
  DEF --> MCP["MCP tool schemas"]
  DEF --> DOC["Reference docs + llms.txt"]
  DEF --> NAT["Native dispatch tables + validators"]
```

Operations are defined once (format decided in Phase 3; candidates: comptime
declarations in the core language, or a JSON Schema file set). Generators
produce every surface. Covered in [API_DESIGN](API_DESIGN.md) and
[AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md).

### Unified dev protocol

All dev surfaces (CLI, MCP, inspector UI, tests) talk to the daemon through one
protocol with these entities: Project, Application, Runtime, Device, Worker,
Session, Transport, Capability, Artifact, Snapshot, Action, Event, Test. The
daemon talks to dev runtimes on devices and to workers. See
[AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md).

```mermaid
flowchart LR
  A["Agent (any MCP client)"] -- stdio --> M["tureen mcp"]
  H["Human"] --> C["tureen CLI"]
  M --> D["Session daemon"]
  C --> D
  I["Inspector UI (loopback)"] --> D
  D -- "loopback / paired encrypted channel" --> R1["Dev runtime: desktop"]
  D -- "paired encrypted channel" --> R2["Dev runtime: phone/tablet"]
  D -- "SSH or paired channel" --> W["Worker: macOS / Windows host"]
  W --> R3["Dev runtime on worker or its devices"]
  D --> V["Vite dev server (loopback)"]
```

### Storage model

- Global content-addressed store for runtimes, plugins and dev
  artifacts, with size limits and garbage collection.
- Per project: only `.tureen/` state (session data, evidence, small caches).
  No native build outputs unless the project has custom native code.
- See [RUNTIME_DISTRIBUTION](RUNTIME_DISTRIBUTION.md).

---

## Related specifications

| Topic | Document |
|---|---|
| Language and toolchain | [LANGUAGE_EVALUATION](LANGUAGE_EVALUATION.md) |
| IPC | [IPC](IPC.md) |
| Public API design | [API_DESIGN](API_DESIGN.md) |
| Runtime distribution and caches | [RUNTIME_DISTRIBUTION](RUNTIME_DISTRIBUTION.md) |
| Plugins | [PLUGIN_SYSTEM](PLUGIN_SYSTEM.md) |
| Targets | [TARGET_MATRIX](../product/TARGET_MATRIX.md) |
| Live reload and Preview | [LIVE_RELOAD](../devloop/LIVE_RELOAD.md) |
| Devices, pairing, workers | [REMOTE_DEVELOPMENT](../devloop/REMOTE_DEVELOPMENT.md) |
| Inspector | [INSPECTOR](../devloop/INSPECTOR.md) |
| Agent protocol, MCP | [AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md) |
| Testing | [TESTING](../agents/TESTING.md) |
| Security | [SECURITY_MODEL](../security/SECURITY_MODEL.md), [DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md) |
