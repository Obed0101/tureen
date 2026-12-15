# 0017. Native surface presentation

- Status: **Proposed** (implementation started as an experimental
  presentation-only slice; platform gates are not all passed)
- Date: 2026-12-15

## Context

Tureen apps render in a single system WebView. Some media and editor apps
need bounded native presentation inside a DOM-sized region while DOM chrome
and input stay in the WebView. The current PAL has windows, WebViews,
messages, schemes, snapshots and standard-module services; this ADR adds an
internal surface interface without changing the plugin ABI. A video editor
can first use WebGL2 and WebCodecs inside the WebView; a native surface is a
later option if that baseline misses measured performance or pixel-fidelity
goals, or if preview and export need one native renderer.

A sidecar-first native extensions design is in flight and defines a shared
operation model and a binary data plane. It leaves native surfaces and GPU
frame handoff as a separate item. The plugin C ABI v1 is frozen and has no
plugin loader yet.

S0a was run on 2026-12-15 (Apple M1, macOS 27.0.1): public CSS transparency
plus `underPageBackgroundColor = clearColor` (and public layer/window knobs)
still produced an opaque white `WKWebView` backing over a sibling
`CAMetalLayer`; only the rejected private `drawsBackground` KVC revealed the
layer ([RESULTS](../../experiments/native-surface/RESULTS.md)).

The full design, platform matrix, API, implementation status and phased plan
are in [NATIVE_SURFACES](../core/NATIVE_SURFACES.md).

## Options considered

1. **Built-in optional `surface` module.** The runtime owns a native layer in
   each window through a new PAL surface interface; the page controls only
   rectangle, clipping, visibility and lifecycle through ordinary registry
   operations. Trusted native producers supply frames separately.
2. **In-process native plugin owns the GPU layer.** Zero-copy and flexible,
   but needs a plugin loader, platform UI types in the C ABI, a new ABI
   version and careful lifecycle enforcement; a crash takes the app down.
3. **Sidecar media engine supplies frames.** Good crash isolation and
   language choice, but a sidecar cannot own a Tureen window view; it sends
   frames to the runtime (CPU/shared memory or a future OS handle channel).
4. **WebGL2 and WebCodecs in the WebView only.** No native API risk and full
   DOM integration, but system-WebView variance and no shared native
   renderer or zero-copy path.

## Decision

1. **Product scope:** a bounded optional capability, **post-1.0, not a 1.0
   blocker**. Design and S0 spikes may proceed now; the minimal profile
   stays unchanged. Arbitrary plugin views, games and native widget embedding
   are explicitly rejected. This is a bounded window-presentation layer for
   media/editors and similar apps, not an editor-only API.
2. **Module and ownership:** add an optional built-in `surface` module
   (`opt` tier: full profile + dev runtime) for desktop targets. The runtime
   owns the native view/layer and presentation through a new PAL contract;
   the page uses `surface.*` operations under explicit
   `surface:read`/`surface:control` permissions and window scopes.
   `surface.getCapabilities` requires `surface:read` and the window scope; it
   is not always callable. `os.supports("surface.create")` remains the
   compiled platform-table check only; apps use `getCapabilities()` and fall
   back on denied/unsupported. Stability is `experimental`.
3. **Fixed stacking invariant:** surfaces always sit above the window
   background and below the window's single WebView document layer. DOM
   content, overlays and input stay above every surface; surfaces are
   click-through and v1 has no native input path. The page leaves a
   transparent hole over the surface rectangle; WebView transparency using
   public platform APIs is a hard gate per platform.
4. **Public APIs only on macOS:** no `drawsBackground`-style private KVC or
   undocumented internals. S0a failed on macOS 27.0.1, so macOS returns
   `E_UNSUPPORTED` with capabilities `available: false`, reason
   `public-api-transparency-unavailable`. WebGL2 + WebCodecs remains the
   macOS baseline; revisit only with a separate ADR/spike.
5. **Windows hosting:** choose the smallest mode that passes S0c; preference
   is windowed transparent, then Window-to-Visual, then full composition
   hosting only if unavoidable. S0c must verify whether Window-to-Visual
   permits host-controlled visual interleaving; if not, the real choice is
   windowed transparent versus full composition hosting. Full visual hosting
   requires forwarding mouse/touch/pen, IME, drag/drop, focus and
   accessibility and needs maintainer acceptance plus regression tests. If
   no mode avoids unacceptable regressions, Windows returns `E_UNSUPPORTED`.
   Until S0c, Windows reports `available: false`,
   `windows-hosting-spike-pending`.
6. **Linux:** support Wayland and composited X11; X11 without a compositor
   returns `E_UNSUPPORTED`. No silent software fallback. Report
   `available: false` with a reason when compositor, RGBA visual or render
   node is unsupported. An explicit dev/CI-only CPU backend (`gpu: false`) is
   acceptable only if clearly not production-equivalent. S0b must still
   prove WebKitGTK transparency/overlay behavior; the GTK surface container
   must share the WebView region/coordinate space because the WebView
   viewport sits below a GTK menu bar when one exists, and `GtkOverlay`
   needs explicit positioning rather than margins/alignment assumptions.
   Until S0b, Linux reports `available: false`,
   `linux-compositor-spike-pending`.
7. **Separate plane boundaries and producer contract:** JSON operations are
   the control plane; a native frame sink is the data plane; the PAL owns
   presentation. The first slice is a built-in/trusted in-process CPU sink
   plus a dev-only test producer (started only in the dev runtime). **No app
   can supply its own frames until producer integration**;
   the first slice is presentation-only validation and the module stays
   experimental/dev-first until a concrete producer path exists. Sidecar
   frames go through the extensions binary data plane (CPU/shared memory
   first); OS-handle transport belongs to the extensions design and/or a
   future additive plugin ABI v2, not this module. Coordinate frame header,
   backpressure and cancellation semantics with extensions early so surface
   adds an adapter, not a second protocol. ABI v1 stays frozen. GPU handle
   import is post-1.0.
8. **WebGL2 + WebCodecs remains the baseline.** Native surfaces are opt-in,
   live in an optional module/profile (`opt`/`full`), and return
   `E_UNSUPPORTED` on unsupported platforms, builds or backends.
9. **Tooling hard contract:** for v1, `ui.screenshot` returns
   `incomplete: true` plus `surfaces` metadata whenever surfaces are present;
   compositing screenshots into `ui.screenshot` is an optional platform
   follow-up. Never return an unflagged WebView-only PNG. Snapshot and
   evidence bundles include surface metadata and visual-test masks; `ui.act`
   targets the DOM placeholder; dev-only frame capture is later under
   existing redaction rules.
10. **Release profiles:** prototype in the dev runtime and locally built full
    runtime. Minimal stays untouched: it registers no surface operations and
does not link the surface manager or PAL backend implementation. Current
    release tooling stages an unsigned candidate plus draft packaging with
    origin manifests for `linux-x64` minimal+full and `macos-<arch>` minimal
    only; publishing is manual and no release origin is configured. Before
    promoting `surface` beyond experimental, publish signed full runtime
    manifests for supported targets (especially macOS) and measure the
    full-profile binary/framework size delta.
11. **SDK helper:** start with a hand-written DOM-element tracking helper in
    `@tureen/api`; keep the runtime API rect-based. It handles
    `getBoundingClientRect`, scroll/resize listeners and axis-aligned
    clipping ancestors; no arbitrary transforms, rounded ancestor clipping
    or `clip-path` in v1. Revisit declarative binding only if real apps need
    it.
12. **Mobile:** no mobile slice in v1; keep mobile on WebGL2 + WebCodecs.
    Revisit iOS `CAMetalLayer` only after desktop S1/S2 ship and mobile hosts
    have required scaffolding, as a separate future ADR/spike.
13. **Phased delivery gated by spikes:** S0a macOS (failed public-API
    transparency gate), S0b Linux pending, S0c Windows pending, S0d data
    plane pending, S1 presentation-only slice implemented but no production
    platform backend available yet, S2 Linux/Windows parity pending, S3
    producer integration and benchmarks pending, S4 optional GPU/mobile
    future.

## Consequences

- The experimental slice lands the control plane, PAL interface, core
  manager, fake-PAL tests, dev tooling contract and SDK helper without
  enabling a real platform backend. macOS is `E_UNSUPPORTED` under the
  public-API-only rule; Linux and Windows report pending-spike reasons until
  S0b/S0c pass.
- Tureen gains a reusable presentation capability shape without changing
  the prebuilt-runtime, app-as-data, capability or single-WebView model.
- Transparency, z-order and input behavior remain platform-sensitive:
  WebKitGTK RGBA/compositor behavior and Windows WebView2 hosting are the
  largest open risks, and Windows full visual hosting remains a large PAL
  change needing maintainer acceptance.
- Surfaces are outside the DOM: apps need a DOM placeholder for layout,
  input and accessibility; snapshots need surface metadata and screenshots
  must either composite surfaces or report incompleteness. The v1 contract
  reports incompleteness; no surface pixel enters release code.
- Sidecar zero-copy is not available until a handle transport exists; CPU
  frame copies have real bandwidth costs at 4K60 and need measurements.
- The `opt` module grows the full profile; measurement of binary/framework
  size delta and signed full-runtime distribution remain follow-ups.
- No app can supply frames yet; the API is not ready for app use until
  producer integration and a platform backend exist.

## Evidence

- Source survey of the PAL, all platform backends, IPC, module registry,
  policy, manifest, plugin ABI and dev/test tooling, plus the implemented
  first slice and tests:
  [NATIVE_SURFACES](../core/NATIVE_SURFACES.md#8-implementation-shape)
  (**VERIFIED (source)** on 2026-12-15; `ctest` `surface`, `runtime`,
  `modules`, `pal_cocoa` passed on macOS 27.0.1).
- S0a macOS public-API transparency experiment:
  [experiments/native-surface/RESULTS.md](../../experiments/native-surface/RESULTS.md)
  (**VERIFIED (experiment)** on macOS 27.0.1/Apple M1: public APIs failed,
  private KVC control rejected).
- Primary platform documentation for WebKitGTK background color, WebView2
  hosting modes and `DefaultBackgroundColor`, DirectComposition, Apple
  `CAMetalLayer`/`IOSurface`/`underPageBackgroundColor`, DXGI shared
  handles, dma-buf, GTK overlay/GLArea and Android TextureView/SurfaceView;
  sources listed in [RESEARCH_SOURCES](../research/RESEARCH_SOURCES.md#native-surfaces-and-gpu-sharing)
  (**VERIFIED (doc)**; Linux/Windows behavior in Tureen is **UNVERIFIED**
  until S0b/S0c).
- Performance or feasibility claims about a production platform backend are
  not made before S0b/S0c, a public-API macOS path or benchmarks exist.
