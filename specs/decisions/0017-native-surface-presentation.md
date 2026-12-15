# 0017. Native surface presentation

- Status: **Rejected** (2026-12-15)
- Date: 2026-12-15

## Context

Tureen apps render in a single system WebView. Some media and editor apps
might want to show frames produced by a native renderer inside a DOM-sized
region while DOM chrome and input stay in the WebView. The existing PAL has
only windows, WebViews, messages, schemes, snapshots and standard-module
services; it has no surface, texture or view-embedding API.

A cross-platform native surface API would have to satisfy a hard stacking
invariant: the native layer sits **below** the WebView document layer so DOM
chrome, click-through input and accessibility stay in the WebView. That makes
public-API WebView transparency over a sibling native layer a hard gate on
every supported platform. The first planned platform was macOS because its
layer hierarchy is the simplest; Linux and Windows would follow only if their
own transparency and hosting spikes passed.

A sidecar-first native extensions design is in flight and defines a shared
operation model and binary data plane. It explicitly leaves native surfaces
and GPU frame handoff as a separate item. The plugin C ABI v1 is frozen and
has no plugin loader yet.

## S0a result

S0a was run on 2026-12-15 on an Apple M1 Mac running macOS 27.0.1. Using only
public APIs (transparent CSS page, `underPageBackgroundColor = clearColor`
and public layer/window properties), `WKWebView` still rendered an opaque
white backing over a sibling `CAMetalLayer`. A diagnostic control using the
private `drawsBackground` KVC revealed the Metal layer and kept the DOM panel
above it, proving the test setup, but that private API is rejected for
Tureen. Details and sampled pixels are in
[experiments/native-surface/RESULTS.md](../../experiments/native-surface/RESULTS.md).
No public `WKWebView` transparency property exists in the macOS 27 SDK
headers inspected.

Because cross-platform support is a hard product constraint, a macOS-only
unsupported result is not sufficient to justify a bounded DOM-embedded
surface API. Linux S0b and Windows S0c were therefore not run.

## Options considered

1. **Built-in optional `surface` module below the WebView.** Cleanest
   cross-platform API and input model, but blocked by the macOS public-API
   transparency gate. Not implemented.
2. **Separate native preview window or full-window preview mode.** Avoids
   WebView transparency on every platform, but loses DOM embedding, DOM
   chrome above the preview and the single-WebView input model. A different
   product feature that would need its own proposal.
3. **Surface above the WebView or a click-through child window.** Avoids
   transparency but breaks DOM overlays, hit testing and accessibility, and
   requires platform-specific input forwarding. Rejected.
4. **Private `drawsBackground` KVC or WebKit SPI.** Technically works today
   but violates the public-API-only constraint and can break on any OS/WebKit
   update. Rejected.
5. **Wait for a public WKWebView transparency API.** Not actionable now;
   revisit only with a new ADR if Apple ships one.
6. **Browser GPU baseline (WebGL2, WebCodecs, WebGPU where available).**
   Full DOM integration, clipping, overlays, input, snapshots and visual
   tests work everywhere the WebView works. A native renderer can later feed
   frames into WebCodecs/canvas as an optional cross-platform bridge without
   adding a Tureen surface API.

## Decision

1. **Reject native surface presentation for Tureen.** Do not add or register
   a `surface` module, operations, permissions, PAL surface ABI, SDK helpers,
   frame sink or generated operation reference. The `full` and `minimal`
   runtime profiles remain unchanged; the experimental control-plane
   implementation explored in PR #63 is not merged.
2. **Public APIs only.** The private `drawsBackground` KVC is not an
   acceptable implementation path.
3. **Cross-platform is a hard gate.** If any required target lacks a
   supported public transparency path, the bounded DOM-embedded API is not
   shipped for the others either. Feature availability must not be advertised
   through an API that can never report `available: true` on all supported
   desktop platforms.
4. **Keep the evidence and design record.** Retain the S0a experiment and
   this rejected ADR/design document so a future proposal starts from the
   measured result instead of repeating it. [NATIVE_SURFACES](../core/NATIVE_SURFACES.md)
   records the design, platform findings and the earlier review constraints.
5. **Recommended app path:** WebGL2 + WebCodecs (and WebGPU where the system
   WebView provides it) inside the WebView. A native renderer or sidecar may
   later produce encoded or shared frames for a WebCodecs/canvas pipeline,
   but that is an app/bridge integration, not a runtime surface module.
6. **Revisit conditions:** a new ADR with a fresh S0a spike is required if a
   public `WKWebView` transparency API appears, or if the product explicitly
   accepts a separate non-embedded native preview window as a different
   feature. Any future surface proposal must still keep plugin ABI v1 frozen
   and separate the JSON control plane, trusted frame data plane and
   proof-of-concept spikes.

If a future proposal revives this design, the earlier review constraints
remain useful: a bounded post-1.0 capability (not games, arbitrary plugin
views or native widget embedding); public APIs only; Linux Wayland and
composited X11 only with explicit unsupported reasons; Windows preferring
windowed transparent, then Window-to-Visual after verifying host-controlled
interleaving, then full composition only if unavoidable; a built-in/trusted
in-process sink plus dev-only test producer first with no app-supplied frames
until producer integration; ABI v1 frozen; `surface.getCapabilities()`
requiring `surface:read` and window scope rather than `os.supports()`; and
`ui.screenshot` reporting `incomplete: true` plus surface metadata rather
than returning an unflagged WebView-only image.

## Consequences

- Tureen does not ship a native surface module now; apps use the WebView's
  GPU stack (WebGL2/WebCodecs/WebGPU where available) as the recommended
  baseline for editor/media preview.
- The S0a result and rejected design are documented; no runtime code,
  permissions, generated SDK or release-profile changes are introduced by
  this ADR.
- A future public WKWebView transparency API or a separately proposed
  pop-out native preview window can be evaluated without inheriting
  unmeasured assumptions from this attempt.
- Sidecar zero-copy frame handoff remains an extensions design topic, not a
  Tureen surface module; plugin ABI v1 stays frozen.

## Evidence

- Source survey of the PAL, all platform backends, IPC, module registry,
  policy, manifest, plugin ABI and dev/test tooling:
  [NATIVE_SURFACES](../core/NATIVE_SURFACES.md#2-platform-feasibility)
  (**VERIFIED (source)** on 2026-12-15).
- S0a macOS public-API transparency experiment:
  [experiments/native-surface/RESULTS.md](../../experiments/native-surface/RESULTS.md)
  (**VERIFIED (experiment)** on macOS 27.0.1/Apple M1: public APIs failed,
  private KVC control rejected).
- Primary platform documentation for WebKitGTK background color, WebView2
  hosting modes and `DefaultBackgroundColor`, DirectComposition, Apple
  `CAMetalLayer`/`IOSurface`/`underPageBackgroundColor`, DXGI shared
  handles, dma-buf, GTK overlay/GLArea and Android TextureView/SurfaceView;
  sources listed in [RESEARCH_SOURCES](../research/RESEARCH_SOURCES.md#native-surfaces-and-gpu-sharing)
  (**VERIFIED (doc)**; Linux/Windows behavior in Tureen remains **UNVERIFIED**
  because S0b/S0c were not run).
- PR #63 explored an experimental control-plane slice and was closed without
  merging after the S0a gate failed; no runtime surface code remains in the
  tree.
