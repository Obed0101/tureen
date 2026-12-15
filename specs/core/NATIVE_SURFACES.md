# Native Surface Presentation

Status: **Rejected** (2026-12-15; design record only). Nothing in this
document is implemented, and [ADR 0017](../decisions/0017-native-surface-presentation.md)
rejects the feature for Tureen's current cross-platform scope. The S0a macOS
experiment and this design record are retained for any future proposal.

## Outcome (2026-12-15)

S0a was run on an Apple M1 Mac running macOS 27.0.1
([RESULTS](../../experiments/native-surface/RESULTS.md)). Using public APIs
only — transparent CSS, `underPageBackgroundColor = clearColor` and public
layer/window knobs — `WKWebView` still drew an opaque white backing over a
sibling `CAMetalLayer`. A private `drawsBackground` KVC control proved the
test setup and is rejected as unacceptable. No public `WKWebView`
transparency property exists in the macOS 27 SDK headers inspected.

Because cross-platform support is a hard product constraint, the bounded
DOM-embedded surface API — whose stacking invariant requires a transparent
WebView over a native layer on every desktop target — was **rejected** rather
than shipping macOS as unavailable or using private APIs. Linux S0b and
Windows S0c were not run after the macOS gate failed. **No `surface` module,
operations, permissions, PAL surface ABI, SDK helper, frame sink or generated
reference exists in the runtime**; minimal and full profiles are unchanged.
PR #63 explored an experimental control-plane slice and was closed without
merging. WebGL2 + WebCodecs inside the WebView (and WebGPU where the system
WebView provides it) remains the recommended baseline.

Other macOS alternatives were considered and rejected or deferred:

- waiting for a public WKWebView transparency API (not actionable; needs a
  new ADR and S0a retry if Apple ships one);
- a separate native preview window or full-window preview mode (avoids
  transparency on all platforms but loses DOM embedding, DOM chrome above the
  preview and the single-WebView input model; a separate product proposal);
- surface above the WebView or a click-through child window (breaks DOM
  overlays, hit testing and accessibility; platform input forwarding is
  fragile);
- private `drawsBackground` KVC/WebKit SPI (violates public-API-only);
- a native renderer feeding WebCodecs/canvas frames (cross-platform, but
  effectively the browser GPU baseline plus an optional app/bridge stream, not
  a runtime surface API).

The earlier review constraints remain recorded here in case a future
proposal revives the design: bounded post-1.0 capability (not games,
arbitrary plugin views or native widget embedding); public APIs only; a
trusted in-process CPU sink plus dev-only test producer first with no app
frames until producer integration; sidecars through the extensions binary
data plane (ABI v1 frozen; OS handles/ABI v2 later); Linux Wayland and
composited X11 only with explicit unsupported reasons; Windows preferring
windowed transparent, then Window-to-Visual only after proving host-controlled
interleaving, then full composition only if unavoidable; `surface.getCapabilities`
requiring `surface:read` plus window scope (not `os.supports`); and
`ui.screenshot` reporting `incomplete: true` plus metadata rather than an
unflagged WebView-only PNG.

Evidence labels used here:

- **VERIFIED (source)**: read in this repository on 2026-12-15; links point
  to the relevant files.
- **VERIFIED (doc)**: read in a primary platform document on 2026-12-15;
  sources are listed in [RESEARCH_SOURCES](../research/RESEARCH_SOURCES.md).
- **UNVERIFIED**: inference or requirement that needs a spike, measurement
  or review. It is not a commitment about platform behavior.

## 1. Problem and scope

### The use case

A video editor currently builds its preview from DOM layers and one `<video>`
element per clip. Many simultaneous sources make seeking and frame
synchronisation slow. The first planned step is WebGL2 and WebCodecs inside
the WebView. A native surface is a possible next step if that baseline cannot
meet measured performance or pixel-fidelity goals, or if the editor wants one
shared native renderer for preview and export.

The editor would need the surface to:

- appear inside a DOM-sized rectangle (a preview viewport), not only
  full-window;
- receive 30–60 fps of rendered frames from a native renderer with multiple
  layers and GPU effects;
- let DOM chrome (selection handles, guides, HUD, menus, fullscreen) draw
  above it;
- clip to rounded corners and the DOM rectangle;
- follow window move/resize, DPI changes, fullscreen and visibility;
- be click-through by default so gestures are handled by the DOM;
- be destroyed on navigation, window close, project change and crash.

### What this capability is

A **surface** is a runtime-owned rectangular presentation layer attached to
one window. The runtime owns the native view/layer, clipping, visibility,
geometry, lifecycle and policy. A trusted native producer supplies frames.
The page controls only placement and visibility of surfaces owned by its own
window.

A surface is **not**:

- a compositor, video decoder, codec, effect engine or export engine;
- an arbitrary native widget or plugin UI embedding API;
- a GPU compute or 3D API;
- a second WebView, or a way to place native content above DOM content;
- a way for page JavaScript to read or write GPU memory or OS handles;
- a promise of HDR, wide-gamut output, arbitrary CSS clipping or CSS 3D
  transforms in the first version.

### The stacking invariant

The window has one WebView document layer and zero or more native surface
layers. The invariant is:

> Native surfaces always stack **above the window background and below the
> WebView document layer**. DOM content, including transparent overlays,
> chrome and hit targets, is always above every surface.

This invariant is chosen deliberately:

- DOM chrome overlays the surface without a second WebView.
- Pointer, touch, keyboard and accessibility input stays in the DOM because
  the WebView covers the window and receives all events. Click-through is the
  default and only input mode in v1.
- The page must leave a transparent hole in its own painting over the
  surface rectangle. The WebView must composite transparently onto the
  native layer underneath. **This transparency is a hard gate on every
  platform**: if a WebView cannot be made transparent over a sibling native
  layer, a surface cannot sit below DOM content on that platform.
- There is no selective DOM hole-punching API in v1. While a window has at
  least one surface, the runtime makes the whole WebView background
  transparent; the page must paint transparent CSS where the surface should
  show and opaque CSS elsewhere (a DOM placeholder with a transparent
  background over the rect, and the app's normal background around it). If
  the page paints an opaque background over the rect, it hides the surface
  just as an opaque DOM element hides anything beneath it.
- Arbitrary DOM ancestor clipping, scroll offsets and transforms are not
  automatically known to the runtime. The SDK helper computes an axis-aligned
  visible rectangle from the element and its clipping ancestors. The runtime
  applies the rectangle and rounded-corner mask. Non-axis-aligned transforms
  and clip paths are out of scope in v1.

### Platform priority and fallback

V1 was scoped to **desktop only**: `macos`, `linux` and `windows`. iOS and
Android return `E_UNSUPPORTED` because their hosts are single full-screen
minimal scaffolds and do not expose the required window, module or
binary-channel surface yet (**VERIFIED (source)**:
[`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm),
[`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java),
[`host.cpp`](../../runtime/src/pal/android/host.cpp)).

The proposed minimum viable slice was:

1. one optional built-in `surface` module and one PAL surface interface;
2. one window, up to a small number of surfaces per window;
3. a trusted in-process CPU sink plus a dev-only test producer for
   presentation validation; no app frame source until producer integration;
4. logical rectangle, uniform rounded-corner clip, z-order within the
   surface stack, visibility and destroy;
5. permission and window scope, destruction on document change, window
   close and quit;
6. a developer-runtime capability report, snapshot metadata and an explicit
   screenshot completeness field.

**Final outcome:** macOS was first, but S0a failed the public-API
transparency gate on macOS 27.0.1. Because cross-platform support is a hard
constraint, the feature was rejected rather than proceeding with only a
subset of desktop targets. S0b (Linux) and S0c (Windows) were not run. There
is no silent DOM fallback and no partial platform surface API. The baseline
remains **WebGL2 + WebCodecs inside the WebView** (plus WebGPU where the
system WebView provides it); apps should measure that path before considering
native frame sources.

## 2. Platform feasibility

### 2.1 Current embedding mechanics (source)

| Target | Current PAL structure | Source |
|---|---|---|
| macOS | `NSWindow` with a plain `NSView` content view; `TureenWebView` (a `WKWebView`) fills it with autoresizing. `underPageBackgroundColor` is set only when `backgroundColor` is given. No transparency switch, Metal, `CAMetalLayer`, or native surface code exists. S0a failed public-API transparency; see [RESULTS](../../experiments/native-surface/RESULTS.md). | [`pal_cocoa.mm`](../../runtime/src/pal/macos/pal_cocoa.mm) |
| Linux | `GtkWindow` contains a vertical `GtkBox` with optional menu bar above a `WebKitWebView`. `webkit_web_view_set_background_color` is called only when `backgroundColor` is given; the PAL does not set an RGBA visual or `app-paintable`. Without a usable DRM render node, the PAL sets WebKit's hardware acceleration policy to `NEVER` and, on X11, `WEBKIT_DISABLE_DMABUF_RENDERER=1`. | [`pal_gtk.cpp`](../../runtime/src/pal/linux/pal_gtk.cpp), [`pal_gtk_memory.cpp`](../../runtime/src/pal/linux/pal_gtk_memory.cpp) |
| Windows | Win32 `TureenWindow` with a windowed WebView2 controller (`CreateCoreWebView2Controller`). `WM_SIZE` sets controller bounds to the full client rectangle. `DefaultBackgroundColor` is set only when `backgroundColor` is given. No composition controller, DirectComposition, D3D or DXGI code exists. `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` is set; there is no `WM_DPICHANGED` handler. | [`pal_win.cpp`](../../runtime/src/pal/windows/pal_win.cpp) |
| iOS | One full-screen `UIWindow`; a `UIViewController` whose view is the `WKWebView`. Desktop window operations and snapshots return `E_UNSUPPORTED`. | [`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm) |
| Android | One Activity; `setContentView(view)` with one full-screen `WebView`; AndroidX WebKit bridge; no byte channel; modules are core only and `modules` settings must be null. Snapshot and eval are unsupported. | [`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java), [`host.cpp`](../../runtime/src/pal/android/host.cpp) |

The PAL currently exposes windows/WebViews, scheme requests, messages,
snapshots and standard-module services only (**VERIFIED (source)**:
[`pal.h`](../../runtime/include/tureen/pal.h),
[`pal_modules.h`](../../runtime/include/tureen/pal_modules.h)). There is no
surface, texture, view-embedding or frame-presentation hook.

### 2.2 Transparency, z-order, clipping, input and DPI

| Target | Proposed mechanism and known constraints | Evidence |
|---|---|---|
| macOS | Would insert a layer-backed `NSView` with a `CAMetalLayer` below the `WKWebView` in the existing content view. AppKit view order gives the surface below DOM; `CALayer.cornerRadius`/`masksToBounds` provide clipping; input stays with the `WKWebView`. **Hard gate FAILED:** S0a showed public CSS transparency plus `underPageBackgroundColor = clearColor` and public layer/window knobs still leave an opaque white `WKWebView` backing over the sibling `CAMetalLayer` on macOS 27.0.1; private `drawsBackground` KVC is rejected. With cross-platform as a hard constraint the feature is rejected. | **VERIFIED (source)** [`pal_cocoa.mm`](../../runtime/src/pal/macos/pal_cocoa.mm); **VERIFIED (experiment)** [S0a RESULTS](../../experiments/native-surface/RESULTS.md); **VERIFIED (doc)** [underPageBackgroundColor](https://developer.apple.com/documentation/webkit/wkwebview/underpagebackgroundcolor), [CAMetalLayer](https://developer.apple.com/documentation/quartzcore/cametallayer) |
| Linux | Replace the box layout with a `GtkOverlay` or equivalent: a `GtkGLArea` as the main child and the `WebKitWebView` as the overlay child on top. GTK 3 overlay children can be positioned per child; `GtkGLArea` has an alpha framebuffer (`has-alpha`) and its own `GdkGLContext`. WebKitGTK documents that `webkit_web_view_set_background_color` only works when the parent window has an RGBA visual and `app-paintable`, and that page CSS background takes precedence. X11 without a compositor has no RGBA visual and must return `E_UNSUPPORTED`; Wayland and composited X11 are the supported target paths; whether `WebKitWebView`'s own `GdkWindow` composites transparently over the GL child is **UNVERIFIED**. No silent software fallback: report `available: false` with a reason when compositor/RGBA visual/render node is unsupported; an explicit dev/CI-only CPU backend (`gpu: false`) is acceptable only if clearly not production-equivalent. With no render node the current PAL disables WebKit acceleration. Input stays with the overlaid WebView. | **VERIFIED (source)** [`pal_gtk.cpp`](../../runtime/src/pal/linux/pal_gtk.cpp), [`pal_gtk_memory.cpp`](../../runtime/src/pal/linux/pal_gtk_memory.cpp); **VERIFIED (doc)** [WebKitGTK background color](https://webkitgtk.org/reference/webkit2gtk/stable/method.WebView.set_background_color.html), [GtkOverlay](https://docs.gtk.org/gtk3/class.Overlay.html), [GtkGLArea](https://docs.gtk.org/gtk3/class.GLArea.html) |
| Windows | Not spiked (S0c not run after the macOS gate failed). Proposed preference: windowed transparent, then Window-to-Visual, then full composition hosting only if unavoidable. Windowed WebView2 is a child HWND and cannot be interleaved with native visuals in the same window; `DefaultBackgroundColor` supports only alpha 0 or 255 and whether a native DirectComposition visual or child window shows through is **UNVERIFIED**. S0c must verify whether Window-to-Visual actually permits host-controlled visual interleaving; if not, the real choice is windowed transparent versus full composition hosting. Full visual hosting (`ICoreWebView2CompositionController::put_RootVisualTarget`) requires forwarding mouse/touch/pen, IME, drag/drop, focus and accessibility (`SendMouseInput`, `SendPointerInput`) and maintainer acceptance plus regression tests; if no mode avoids unacceptable regressions, Windows would be `E_UNSUPPORTED`. | **VERIFIED (source)** [`pal_win.cpp`](../../runtime/src/pal/windows/pal_win.cpp); **VERIFIED (doc)** [Windowed vs visual hosting](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/windowed-vs-visual-hosting), [DefaultBackgroundColor](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2controller2), [CompositionController](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2compositioncontroller), [DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal) |
| iOS | Put a `UIView`/`CAMetalLayer` beneath the `WKWebView` in a container view controller. `UIView.isOpaque`, `backgroundColor` and `scrollView.backgroundColor` are public knobs, but transparent `WKWebView` over a Metal layer is **UNVERIFIED**. Input stays with `WKWebView`. Layers clip with corner radius and masks. Not in v1. | **VERIFIED (source)** [`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm); **UNVERIFIED** transparency |
| Android | A `FrameLayout` with `TextureView` or `SurfaceView` beneath a transparent `WebView`. Android documents that `TextureView` supports alpha, rotation and clipping but copies internally and is slower; `SurfaceView` punches a hole and is more efficient but has composition-order and alpha constraints (arbitrary alpha only from API 34). WebView transparency under hardware acceleration is **UNVERIFIED**. Not in v1. | **VERIFIED (source)** [`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java); **VERIFIED (doc)** [TextureView](https://developer.android.com/reference/android/view/TextureView), [SurfaceView](https://developer.android.com/reference/android/view/SurfaceView) |

Common geometry rules for the desktop implementation:

- **Coordinates:** `rect` is in CSS logical pixels relative to the WebView
  viewport's top-left corner. On macOS and Windows the WebView fills the
  content area when page zoom is 100% (Tureen does not expose page zoom). On
  **Linux** the WebView viewport sits below the GTK menu bar when a menu bar
  exists, so `rect` is not simply the window content area without an offset:
  the surface container must share the WebView region/coordinate space (or
  subtract the menu-bar allocation and clip), and `GtkOverlay` needs explicit
  positioning through `get-child-position`/container layout rather than
  margin/alignment assumptions. The PAL converts logical coordinates to
  backing pixels using the window's current scale factor; the producer's
  frame size is independent and is stretched to the rect. The runtime clips
  the rect to the window content bounds, never an error for partial
  off-screen or scrolled positions.
- **Rounded corners:** uniform `cornerRadius` in logical pixels, clamped by
  the runtime to `min(rect.width, rect.height) / 2`. DOM borders painted over
  the rect should use the same radius. Per-corner radii and arbitrary masks
  are future work.
- **DPI and resize:** the native layer sits in the window view hierarchy and
  is laid out with the window; the page re-sends `rect` when its layout
  changes. macOS needs a backing-change notification; Linux uses the GTK
  scale factor and configure events; Windows needs a new `WM_DPICHANGED`
  handler and per-monitor scale conversion. The runtime emits no separate
  geometry event in v1; the SDK tracks layout changes in the page.
- **Fullscreen and window events:** window content resize, fullscreen,
  minimize and hide remain owned by the existing window path. The native
  layer follows the content view and is hidden while the window is hidden or
  minimized. Presentation is paused when the window is occluded or not
  visible to avoid burning GPU and CPU.
- **Multiple surfaces:** non-overlapping is the expected layout. Surfaces
  stack above the background and below the WebView; `z` orders surfaces among
  themselves (higher above lower; ties by creation order).
- **Accessibility:** the native surface is not an accessibility element. The
  page must place a DOM element over the rect (for example a transparent
  `div` with `role="img"` and an accessible name) that also receives pointer
  input. The runtime cannot synthesize meaningful semantics from pixels.
- **Snapshot and tools:** on Linux, `tureen_pal_window_snapshot` calls
  `webkit_web_view_get_snapshot`, which captures the WebView, not sibling GL
  widgets; macOS, Windows, iOS and Android snapshots return
  `E_UNSUPPORTED` (**VERIFIED (source)**). A native surface is outside the
  DOM accessibility tree and the existing DOM snapshot. Section 8 defines the
  tooling contract.

Lifecycle, fullscreen and tooling status per target:

| Target | Window/fullscreen and lifecycle | Snapshot and test tooling | GPU sharing |
|---|---|---|---|
| macOS | `NSWindow` fullscreen supported and queried; `on_close`/`on_document` callbacks exist; no surface cleanup hook yet. | PAL snapshot `E_UNSUPPORTED`; dev loop exists on macOS CLI tests but screenshots are Linux-only in this phase (**VERIFIED (source)**). | Metal/`CAMetalLayer`; IOSurface cross-process documented, no handle channel in Tureen. |
| Linux | GTK fullscreen state query; destroy/configure callbacks; no surface cleanup hook yet. | WebView-only snapshot implemented; dev bridge/semantic UI/screenshots work (Linux **VERIFIED**). | GL/EGL/`GtkGLArea`; DMA-BUF cross-process fd requires a handle channel; no-render-node hosts disable acceleration. |
| Windows | `WM_SIZE`/`WM_MOVE`/`WM_CLOSE` exist; no fullscreen query and no `WM_DPICHANGED`; no surface cleanup hook yet. | PAL snapshot and dev screenshots `E_UNSUPPORTED`; dev loop exists on hosted runner with limitations (**VERIFIED (source)**). | DXGI shared textures/DirectComposition; NT handle requires a handle channel; hosting mode unverified. |
| iOS | Single full-screen scene; close/detach on scene disconnect; desktop window/fullscreen operations return `E_UNSUPPORTED`. | Snapshot `E_UNSUPPORTED`; minimal host fixtures only; no inspector/integration test harness. | Metal/IOSurface in-process; no sidecars or process spawn. |
| Android | Single full-screen Activity; `onDestroy` stops host; desktop window ops `E_UNSUPPORTED`. | Snapshot/eval/byte channel not implemented; host smoke tests only; no surface APIs or modules. | SurfaceView/TextureView/HardwareBuffer via JNI/NDK, not built; no sidecar path. |

## 3. Architecture options

### Option A — built-in `surface` module (recommended)

The runtime owns a platform surface layer through a new PAL interface. A
small optional module registers `surface.*` operations in the normal
operation registry, applies the policy engine and owns lifecycle, limits and
producer registration. A PAL implementation attaches the layer below each
window's WebView, composites frames, and exposes standard window services.

How pixels arrive is a **separate interface** from the page API:

1. **CPU frames** from a runtime-integrated producer, future native extension
   or sidecar binary data plane: pixels are copied into a runtime texture.
2. **GPU handles** (for example IOSurface, DMA-BUF or DXGI shared texture)
   imported from a trusted in-process producer or a future handle transport.
3. A later **in-process drawable callback** in a future additive plugin ABI,
   where the runtime owns the layer and gives a trusted plugin a drawable to
   render into on the render thread.

The page never supplies pixels directly through this module. That keeps the
capability model and the frame data plane separate.

Why this fits Tureen's invariants: it is a built-in profile module (the app
is data, the runtime is prebuilt), its operations are defined once in
`runtime/ops/` and generated into the SDK, CLI and docs, the PAL keeps one
cross-platform interface, and every call passes the capability engine.
Platforms or builds without it return `E_UNSUPPORTED`.

### Option B — in-process native plugin owns the GPU layer

A plugin runs in the runtime process, creates its own platform view or GPU
surface and asks the runtime to attach it.

Advantages: zero-copy rendering into a native layer; the plugin can use its
own Metal/EGL/D3D context; no frame copies through the runtime.

Costs: the plugin loader is **not implemented** (**VERIFIED (source)**:
manifest parsing only records `has_plugins`,
[`manifest.cpp`](../../runtime/src/core/manifest.cpp); v1 ABI is frozen and
unloaded, [ADR 0011](../decisions/0011-plugin-c-abi-v1.md)); a plugin would
need platform UI toolkit types or window handles in the ABI, and mistakes in
view hierarchy, threads or handles crash the whole app. It also lets plugin
code bypass runtime geometry, clipping and lifecycle unless the API is
designed carefully. This is better offered later as a **runtime-owned
drawable handoff** in an additive v2 plugin ABI, not as plugin-owned views.

### Option C — sidecar media engine feeds frames

A separate process (for example an existing media engine or codec pipeline)
renders offscreen. It cannot own an `NSView`, `HWND`, `GtkWidget` or
`SurfaceView` in Tureen's window without the runtime proxying presentation.

Three frame paths are possible:

- **Encoded stream to WebCodecs in the WebView.** No native surface API is
  needed; crash-isolated; works with the existing web stack. Adds encode and
  decode latency, codec configuration and system-WebView codec variance. It
  is the best fallback and part of the baseline.
- **CPU frames into the runtime surface sink.** Crash-isolated, portable, and
  compatible with a future sidecar binary data plane. Costs at least one CPU
  copy per frame and a GPU upload.
- **GPU handle handoff** (IOSurface, DMA-BUF, DXGI shared texture). Zero-copy
  in principle, but requires an OS handle-passing channel and per-platform
  synchronization. The current sidecar model is stdio; pipes do not pass
  file descriptors or NT handles, and the handle-transfer part of the
  sidecar-first extensions design is not yet defined. Implementing that
  transport here would duplicate the extensions data-plane work.

### Option D — WebGL2 and WebCodecs in the WebView (baseline)

No new PAL, API or platform risk. DOM clipping, transforms, input,
accessibility, snapshots and visual tests work as they do today. Costs are
system-WebView feature and performance variance, no shared native
renderer/export engine, and limited control over multi-source decode and
frame pacing. It should be the default approach for apps and the comparison
baseline for any native surface benchmark.

### Comparison

| Criterion | A: built-in module | B: plugin-owned view | C: sidecar frames | D: WebGL2/WebCodecs |
|---|---|---|---|---|
| Runtime owns geometry/clipping/lifecycle | Yes | Only by convention | Yes (with A) | WebView owns it |
| Works with DOM overlays and DOM input | Yes (if transparent WebView gate passes) | Yes | Yes (with A) | Yes |
| Zero-copy GPU path | In-process producer; sidecar later | Yes in process | Needs handle transport | Stays in WebView; no native sharing |
| Crash isolation from runtime | Producer may be sidecar later | No (in-process) | Yes | WebView process |
| Plugin loader required | No for control plane | Yes | Extensions design | No |
| Plugin ABI v1 unchanged | Yes | No (needs v2) | Yes | Yes |
| Cross-platform PAL work | One per platform | One per plugin/platform | Transport work | None |
| Fits "pay for what you use" | Optional module/profile | Plugin | Optional sidecar | Zero native code |

### Recommendation

Choose **Option A** as the presentation capability, keep **Option D** as the
app-facing baseline, integrate sidecar frame producers through the **sidecar
binary data plane** rather than a second protocol (Option C), and defer
direct plugin drawables to an additive ABI v2 (Option B). The first
implementation should not depend on the plugin loader or the extensions
binary plane: a built-in producer or a dev-only test producer plus CPU frame
submission is enough to validate compositing, geometry, clipping, input and
lifecycle.

## 4. API and protocol sketch

The examples and schemas below are **proposals**; they are not in
`runtime/ops/` and do not generate SDK code yet. Names follow
[API_DESIGN](API_DESIGN.md#naming).

### Module and permissions

Module `surface`, tier `opt` (available in `full` profile and the dev runtime
when implemented), desktop platforms only, `stability: experimental`.

| Permission | Meaning |
|---|---|
| `surface:read` | Query surface backend capabilities and list surfaces in the calling window. |
| `surface:control` | Create, place, show, hide, reorder and destroy surfaces owned by the calling window. |

No default capability grants either permission. Operations accept the
optional target `window` label like `window.*`, defaulting to the calling
window, and use the `window` value scope so capabilities constrain labels
and origins. A surface belongs to the calling window and document; there is
no cross-window attach or surface transfer in v1.

### Operations

| Operation | Parameters (proposed) | Result | Notes |
|---|---|---|---|
| `surface.getCapabilities` | `{ window? }` | `{ available, reason?, backends, formats, colorSpaces, maxSurfaces, maxWidth, maxHeight, cornerRadius }` | Requires `surface:read` and window scope; it is not always callable. `available` is false when the platform, compositor or build profile cannot present. `backends` includes `name`, `gpu`, `cpuFrames`, `gpuImport` (future), `transparent`. |
| `surface.list` | `{ window? }` | array of `{ id, rect, pixelWidth, pixelHeight, visible, z, cornerRadius, hasFrame }` | Only surfaces of the target window. No pixels are returned. |
| `surface.create` | `{ id, window?, width, height, rect, cornerRadius?, pixelFormat?, colorSpace?, visible?, z? }` | `{ id }` | `id` is a per-window label (`[a-z0-9_-]{1,64}`); duplicate is `E_ALREADY_EXISTS`. `width`/`height` are frame pixels (1–16384, bounded total area); `rect` is `{x,y,width,height}` in logical CSS pixels; `cornerRadius` defaults to 0; `pixelFormat` is `bgra8` or `rgba8` (premultiplied alpha); `colorSpace` is `srgb`; `z` defaults to 0; `visible` defaults to true. Returns `E_UNSUPPORTED` when capabilities are unavailable. |
| `surface.setRect` | `{ id, window?, rect, cornerRadius? }` | `null` | Replaces logical rectangle and optionally radius. The runtime clamps to the window content bounds; it does not know DOM layout. |
| `surface.setVisible` | `{ id, window?, visible }` | `null` | Hiding releases no producer; it stops presentation and pauses frame consumption. |
| `surface.setZOrder` | `{ id, window?, z }` | `null` | `z` in a bounded integer range; order is among surfaces only, never relative to DOM. |
| `surface.destroy` | `{ id, window? }` | `null` | Detaches and releases all native resources. Unknown id returns `E_NOT_FOUND`. Also called implicitly on navigation, window close and quit. |

`surface.create` attaches the surface to the window; `surface.destroy`
detaches and releases it. There is no detached-but-alive state and no
cross-window attach/re-attach operation in v1. There is also no input-mode
parameter: v1 has only the DOM input invariant from section 1 (surfaces
never receive native input). A separate attach/detach or native-input mode is
future work.

Events:

- `surface.lost` with `{ id, reason }` (`"producer-ended"`,
  `"producer-failed"`, `"gpu-reset"`, `"window-backend-lost"`), emitted to
  the owning window. It is lossless: it is not coalesced, and a second loss
  for the same surface is not emitted. The page should fall back to its DOM
  or WebGL path on this event.
- `surface:scale-changed` with `{ dpr }` if the window backing scale changes
  in a way the page cannot infer from `window.devicePixelRatio` (a spike
  decides whether this is needed; macOS backing changes are normally visible
  to the page as a resize or media-query change).

### TypeScript shape (sketch)

```ts
import { surface } from "@tureen/api";

const caps = await surface.getCapabilities();
if (caps.available) {
  await surface.create({
    id: "preview",
    width: 1920,
    height: 1080,
    rect: { x: 320, y: 96, width: 960, height: 540 },
    cornerRadius: 8,
  });
  const off = surface.onLost((e) => {
    void e; // switch to WebGL2 fallback
  });
  // On layout, scroll or resize (sketched as SDK helper):
  // elementRect = intersect(getBoundingClientRect(), ancestors' clip rects)
  await surface.setRect({ id: "preview", rect: elementRect, cornerRadius: 8 });
  // Later: await surface.destroy({ id: "preview" }); off();
}
```

The generated SDK calls would be typed from the operation definitions; a
hand-written DOM-element tracking helper in `@tureen/api` would handle
`getBoundingClientRect`, scroll/resize listeners and axis-aligned clipping
ancestors, while keeping the runtime API rect-based. It would not handle
arbitrary CSS transforms, rounded ancestor clipping or `clip-path` in v1;
declarative binding would be revisited only if real apps needed it. None of
this is implemented.

### Error and unsupported behavior

- Operation platforms exclude mobile in v1. Policy reports unsupported
  platform before permission and argument checks, matching the current order
  ([SECURITY_MODEL](../security/SECURITY_MODEL.md#phase-3-implementation)).
- A desktop runtime built without the module does not register the
  operations; calls fail with the existing unknown-operation error
  (`E_UNSUPPORTED` behavior).
- A desktop runtime with the module but without a usable backend returns
  `surface.getCapabilities().available = false` with a reason and
  `E_UNSUPPORTED` from `surface.create`; it does not create a half-attached
  layer or silently fall back.
- Invalid ids, duplicate ids, malicious dimensions, straddling offsets,
  invalid formats/color spaces, unknown surfaces and over-limit counts return
  `E_INVALID_ARGUMENT`, `E_ALREADY_EXISTS`, `E_NOT_FOUND` or `E_LIMIT`.
- `os.supports("surface.create")` reflects only the compiled platform table,
  like other operations. It is not a runtime capability query; apps must use
  `surface.getCapabilities()`. This limitation is documented rather than
  changing `os.supports` semantics.

### Producer-side (native) interface sketch

This interface is internal to the runtime and trusted native producers; it
is not exposed to page JavaScript.

```c
/* Runtime-owned descriptor; values validated before reaching the PAL. */
typedef struct tureen_surface_desc {
  int32_t pixel_width, pixel_height;
  int32_t format;        /* BGRA8 or RGBA8, premultiplied */
  int32_t color_space;   /* sRGB */
  double rect_x, rect_y, rect_w, rect_h; /* logical CSS pixels */
  double corner_radius;
  int32_t z;
  int32_t visible;
} tureen_surface_desc;

typedef struct tureen_frame_desc {
  int32_t width, height, stride, format, color_space;
  uint64_t sequence;      /* monotonically increasing per producer */
  uint64_t timestamp_ns;  /* presentation time hint; 0 = now */
} tureen_frame_desc;

/* Presented by a trusted in-process producer; latest-wins, bounded queue. */
tureen_status surface_sink_submit_cpu(uint64_t window_id, const char *surface_id,
                                     const tureen_frame_desc *frame,
                                     const uint8_t *pixels, size_t len);
```

A future GPU-handle submission has a platform-tagged descriptor (IOSurface
reference, DMA-BUF fd plus modifier and fence, DXGI shared handle plus
keyed mutex/fence) and is available only behind a trusted handle channel. The
runtime owns frame queues, limits, pacing and destruction. Page operations
never reach this interface.

## 5. Native data plane and GPU sharing

### Control plane, frame data plane, presentation

These are separate contracts:

- **Control plane:** JSON operations in the registry, validated and
  authorized by the policy engine; events back to the page. Only geometry,
  visibility and lifecycle, no pixels.
- **Frame data plane:** trusted native frames: CPU buffers, shared memory or
  platform GPU handles with metadata and synchronization. It is not the
  JSON IPC bridge and not the custom-scheme byte channel.
- **Presentation:** the PAL-owned native layer, clipping, scaling,
  composition with the WebView and lifecycle.

The existing binary channel is **not** a frame transport. It is an HTTP-like
request/response: JS sends one body per call with the envelope in the query
string, the response is one body, native-to-JS streams are pull-based via the
scheme, JS-to-native streams are not implemented, and Android has no byte
channel (**VERIFIED (source)**:
[IPC](IPC.md#phase-2-implementation),
[`bridge.js`](../../runtime/src/js/bridge.js)). At 1080p60 a BGRA8 frame is
about 8.3 MB (about 0.5 GB/s), and 4K60 is about 2.0 GB/s, before copies.
Creating a scheme request per frame and copying into an IPC call is not a
viable frame path. The control plane stays JSON; frames use the native sink
and the extensions binary data plane.

### Platform paths

| Target | Presentation backend | In-process zero-copy | Out-of-process options | Synchronisation notes |
|---|---|---|---|---|
| macOS | `NSView` with `CAMetalLayer`; Metal drawable presented with a command buffer (`presentDrawable:`), layer color space and `displaySyncEnabled`. | Producer renders directly into the runtime's drawable or shares an IOSurface-backed texture; Metal device and layer are owned by the runtime or shared by agreement. | `IOSurface` is documented as shareable across processes. Passing it requires a Mach port/XPC or file-descriptor channel, neither of which exists in the stdio sidecar model today. CPU frame copies remain. | `nextDrawable` blocks when the pool is exhausted; release drawables promptly and avoid blocking the UI thread. Cross-process IOSurface needs an explicit completion signal (shared event or Mach semaphore) if the producer writes asynchronously. |
| Linux | `GtkGLArea` with OpenGL/OpenGL ES (`has-alpha`), or an equivalent GL/EGL drawing area; Mesa/EGL import of DMA-BUF. | In-process EGLImage from a DMA-BUF or shared GL context, subject to GPU/driver compatibility. | DMA-BUF is a file descriptor passed between processes (for example over a Unix domain socket with `SCM_RIGHTS`; kernel documentation requires `FD_CLOEXEC` and explicit/implicit fences). Tureen sidecars use stdio; a Unix socket handle channel would be new. CPU upload (for example `glTexSubImage2D` or Cairo fallback) works without handles. | DMA-BUF sync is implicit via fences or explicit `sync_file`; CPU access needs `DMA_BUF_IOCTL_SYNC`. On no-render-node machines the PAL disables WebKit acceleration; a native GPU surface must report `gpu: false` or `E_UNSUPPORTED`, not claim hardware acceleration. |
| Windows | DirectComposition visual with a DXGI swap chain (D3D11/D3D12), clipped and transformed by the composition tree; or a runtime-owned child surface if the spike proves a simpler windowed path. | In-process D3D device or shared texture; zero-copy if the runtime and producer share a device or open the same texture. | DXGI shared textures (`D3D11_RESOURCE_MISC_SHARED_NTHANDLE` plus `CreateSharedHandle`) can be opened by another device/process; an NT handle must be duplicated or transmitted over a handle-capable channel (named pipe with duplication or a broker). Stdio cannot carry it. | DXGI shared textures need keyed mutex or D3D12 fence synchronization; DirectComposition commits are on its own composition thread. Host must validate handles and not accept names that another process can squat. |
| iOS (later) | `UIView` with `CAMetalLayer` in the view controller container. | Same-process Metal/IOSurface only; no sidecars on iOS. | None in practice (process spawning is unavailable). | Same Metal drawable rules; no extra cross-process contract. |
| Android (later) | View hierarchy `TextureView` (alpha/clipping, extra copy) or `SurfaceView`/`SurfaceControl` (efficient, composition-order limits), plus `HardwareBuffer`/EGL external memory. | Same-process EGL/Vulkan external memory; would need JNI plumbing in the Java host. | Android can pass `Surface`/`HardwareBuffer` over Binder, but Tureen has no such transport and no sidecar support in the host. | Fence synchronization per EGL/Vulkan; API-level and driver differences need testing. |

Sources: **VERIFIED (doc)** [IOSurface](https://developer.apple.com/documentation/iosurface),
[CAMetalLayer](https://developer.apple.com/documentation/quartzcore/cametallayer),
[dma-buf](https://docs.kernel.org/driver-api/dma-buf.html),
[IDXGIResource1::CreateSharedHandle](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgiresource1-createsharedhandle),
[DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal).
All feedback-loop, latency and zero-copy claims are **UNVERIFIED** until
measured on hardware; driver and compositor behavior is the main risk.

### Copy costs, latency, backpressure and cancellation

A CPU frame path performs at least: producer write → runtime/shared buffer
copy → staging upload → GPU present. At 1080p BGRA8 that is about 8.3 MB per
frame and at 4K about 33.2 MB per frame; at 60 fps these are about 0.5 and
2.0 GB/s per copy (**UNVERIFIED** arithmetic estimate, not a benchmark). It
may be acceptable for bring-up and small viewports, but 4K60 multi-layer
work needs shared memory or zero-copy handles and a benchmark.

The runtime frame sink policy:

- **Latest-wins bounded queue** (default depth 1–2): when the producer
  outruns presentation, the oldest queued frame is dropped and the newest
  shown; the producer can observe drops through counters or a return code.
  This avoids input and seek latency growing behind stale frames.
- **Presentation threaded:** CPU copies and GPU uploads happen off the main
  thread where the platform allows; only layer/present calls that require the
  UI thread run there. A slow producer never blocks the UI thread.
- **Visibility/occlusion:** hidden, minimized or fully occluded windows pause
  consumption; the producer sees backpressure (`E_BUSY`/paused) instead of
  queue growth. `surface.lost` is not emitted for a paused window.
- **Cancellation:** destroy, navigation, window close and quit cancel queued
  frames, release handles and drop late submissions. A producer callback
  racing with destroy must observe a closed handle and return cleanly.
- **Color and format:** v1 input is 8-bit RGBA/BGRA premultiplied sRGB; the
  runtime validates dimensions, stride, byte length and overflow before any
  copy or upload. HDR/wide-gamut and video pixel formats (NV12/P010) are
  future work; for now a decoder renders into RGBA8 or uses WebCodecs.

## 6. Lifecycle, security, failure isolation and packaging

### Lifecycle

A surface moves through `created → presenting ↔ hidden → lost → destroyed`.
The runtime is the sole owner of the native resource.

- **Create:** validates capability and arguments, checks the window still
  exists, creates the native layer, attaches it below the WebView and sets
  the rect. If any step fails, nothing remains attached and the call returns
  a stable error.
- **Navigation:** the existing document-change callback cancels the old
  document's calls; it also destroys every surface owned by that window's
  document and emits no events to the new document. A reload starts with no
  surfaces. The page must create them again.
- **Window close and quit:** destroyed with the window before the PAL window
  pointer is invalid. A close guard does not keep surfaces alive after the
  page finally forces close. App quit follows the same path.
- **Project change:** the app destroys surfaces explicitly or lets its
  document navigation do it; there is no implicit project state in the
  runtime.
- **Producer end/failure:** a producer that finishes normally or crashes
  causes `surface.lost`, clears the last frame to transparent/window
  background, and keeps the window and page alive if it was a sidecar.
- **GPU reset/backend loss:** recreate where the platform supports it, or
  emit `surface.lost` with `gpu-reset`/`window-backend-lost`; never return
  stale GPU resources.
- **Cleanup order:** remove from the layer hierarchy, stop presentation,
  cancel pending frames, release GPU textures/handles, close OS handles, then
  free the surface record. Destruction is idempotent internally; a second
  page `destroy` returns `E_NOT_FOUND`.

### Security

- **Capability gate:** `surface:read`/`surface:control` are ordinary
  permissions with window and origin scopes; deny rules win; sub-frames get
  no IPC as today. Creating a surface for another window needs that window
  label in scope and the same origin/capability rules.
- **No page handles or pixels:** the page can only set geometry and
  visibility of surfaces in its own window. It cannot pass pointers, file
  descriptors, shared handles or arbitrary buffers. Frame submission is only
  callable from trusted native code with a runtime-issued handle.
- **Producer trust:** built-in producers and in-process plugins run with the
  app's privileges, like plugins today. Sidecar producers are the isolation
  boundary; their frames are untrusted data and must pass descriptor,
  dimension, stride, format, size and handle-type validation before upload or
  import. Never accept a path or handle value from JSON.
- **No pixel exfiltration:** existing DOM APIs cannot read the native layer.
  The WebView snapshot does not read it. Developer-only frame capture, if
  added, is restricted to the dev runtime and subject to the same redaction
  rules as screenshots.
- **Resource limits:** per-window surface cap (proposed 8), per-surface
  dimension and total pixel/byte cap, bounded z and corner values, bounded
  frame queue, bounded event rate (lifecycle events are lossless but
  per-surface). Failures return `E_LIMIT`, never allocate unbounded memory.
- **C++ boundary:** frame descriptors and PAL calls are validated in core;
  PAL implementations validate again before platform calls. Add ASan/UBSan
  and fuzz targets for frame descriptors and surface state transitions. A
  malicious page can hide or move a surface but cannot make the runtime read
  or write memory outside the surface's own resources.

### Failure isolation

- A sidecar crash cannot crash the runtime; the surface is detached and the
  page gets `surface.lost`.
- An in-process plugin or runtime bug is not sandboxed; the whole app can
  crash, as with native plugins today. This is documented, not hidden.
- A hung producer stops advancing frames; presentation keeps the last frame
  or clears if none, input and DOM remain responsive. Frame submission never
  blocks the UI thread indefinitely.
- A renderer GPU process crash on the WebView side is handled by the WebView
  engine today; surface resources are independent and must be revalidated or
  marked lost if the window's WebView is replaced.

### Packaging, signing and platform limits

- No module is built or shipped; the proposal was an optional `opt` module
  for full profile/dev runtime, and the **minimal profile would stay
  untouched** ([ADR 0010](../decisions/0010-module-settings-and-session-grants.md)).
  Current release tooling stages an unsigned release candidate plus draft
  packaging (`release.yml`), and `runtime/ci/release_prepare.py` stages
  origin manifests for `linux-x64` minimal+full and `macos-<arch>` minimal
  only; publishing is manual and no release origin is configured. No
  platform framework is linked for this rejected design (**UNVERIFIED** size
  impact had it been built; measure if revived).
- No new plugin files or lockfile entries are needed for the built-in
  module. A future producer plugin follows the existing plugin hash,
  manifest and signing rules; a sidecar follows `bundle.externalBin` and
  signing rules. Embedded-library loading on iOS/Android remains
  **UNVERIFIED** ([ADR 0007](../decisions/0007-module-selection.md)).
- Bundles using surfaces declare the same app manifest; no new manifest
  fields are required in v1. If a producer needs manifest configuration, it
  belongs in `modules.surface` or the extensions manifest, decided with the
  extensions design.
- Linux Flatpak/AppImage sandboxing must allow GPU/DRM access and any handle
  passing; the current runtime already probes `/dev/dri/renderD*`, and
  distributions without a render node must get `available: false` or a CPU
  path. Wayland and X11 differ in compositor support for RGBA windows.
- macOS App Store/sandbox and Windows packaging have no new entitlements in
  this design; sidecar process launch remains governed by `process` rules.

## 7. Relationship to sidecar-first native extensions

This capability was designed to proceed as a built-in module independent of
extensions but sharing their operation model and binary data plane. It was
**rejected before implementation**; no frame-source integration, sidecar
adapter or ABI change was made, and plugin ABI v1 stays frozen. The notes
below are retained for any future proposal.

- **Do not wait for extensions to build the control plane or run the
  compositing spike.** Surface operations are normal registry operations.
  The PAL compositing work, geometry, lifecycle, permissions and tooling
  contract do not need a plugin loader or a sidecar protocol.
- **Do wait for the extensions design before defining the public frame
  source API for sidecars or third-party native code.** The sidecar-first
  design owns the extension manifest/loader, operation dispatch for
  extensions and the binary data plane. This document defines the runtime
  sink's needs: frame header (width, height, stride, format, color space,
  sequence, timestamp), latest-wins flow control, cancellation, bounded
  queues, and optional platform handle transfer. The extensions data plane
  should carry CPU/shared-memory frames and, if adopted, a negotiated
  OS-handle transport; surface code should implement an adapter, not a
  competing transport.
- **Boundary:** control plane = registry operations; frame data plane =
  extensions binary plane or trusted in-process calls; presentation =
  runtime-owned surface module/PAL. Sidecars never own Tureen windows or
  views; they hand frames to the runtime.
- **ABI:** plugin C ABI v1 stays frozen. Surface operations are built-in
  modules and do not change it. An in-process drawable handoff or GPU handle
  ABI needs a future additive v2 entry or appended host callbacks, designed
  with the extensions plugin loader, never by editing v1.
- **Overlapping decisions:** the extensions design should reserve a frame
  source/sink model, handle-passing negotiation and crash semantics; this
  design should own the window attachment, view hierarchy, compositing,
  clipping and tooling contract. If the extensions design chooses a sidecar
  protocol that cannot pass OS handles, the first integration is CPU frames
  or encoded streams to WebCodecs; zero-copy sidecar frames are deferred.

## 8. Implementation shape

All of this is **not implemented**; the design was rejected after S0a and the
experimental exploration in PR #63 was closed without merging. Locations below
are where a future proposal would live (path links may refer to absent files):

1. **Platform interface:** a new internal header
   `runtime/include/tureen/pal_surface.h` (included alongside `pal.h`),
   keeping the same rules: UI calls on the main thread, `TUREEN_UNSUPPORTED`
   for unavailable platforms, opaque handles and callbacks that always
   complete once. Sketch:

   ```c
   typedef struct tureen_surface tureen_surface;

   tureen_status tureen_pal_surface_capabilities(const tureen_window *w,
                                                 tureen_surface_caps *out);
   tureen_status tureen_pal_surface_create(tureen_window *w,
                                           const tureen_surface_desc *d,
                                           tureen_surface **out);
   tureen_status tureen_pal_surface_set_rect(tureen_surface *s, const tureen_rect_f *r,
                                             double corner_radius);
   tureen_status tureen_pal_surface_set_visible(tureen_surface *s, int visible);
   tureen_status tureen_pal_surface_set_z(tureen_surface *s, int z);
   tureen_status tureen_pal_surface_submit_cpu(tureen_surface *s,
                                               const tureen_frame_desc *f,
                                               const uint8_t *pixels, size_t len);
   /* Future: tureen_pal_surface_import_handle(...). */
   tureen_status tureen_pal_surface_destroy(tureen_surface *s);
   ```

   PAL callbacks into core are limited to a presentation-state change (for
   example occlusion/scale/backend loss) delivered on the main thread. The
   PAL owns native resource creation and destruction; core never touches an
   `NSView`, `GtkWidget` or `HWND`.

2. **Core surface manager:** `runtime/src/core/surface.h/.cpp` owns the
   per-window surface map, limits, producer handles and frame queues. It is
   wired into existing lifecycle points in
   [`runtime.cpp`](../../runtime/src/core/runtime.cpp): `handle_document`,
   `handle_close`, `quit`, `window close` and geometry callbacks. It exposes a
   C++ sink to in-process modules/producers and an adapter point for the
   future extensions bridge. No new IPC message kind is needed.

3. **Module and ops:** `runtime/ops/surface.json` defines operations,
   permissions, platforms and events; generated tables, SDK, docs and
   `operations.json` come from `tureen-opgen` (change definitions, run
   `generate`, never edit generated files). Handlers live in
   `runtime/src/modules/surface_module.cpp`, registered only for the
   appropriate profile. `surface:read`/`surface:control` flow through the
   existing policy engine without a special case.

4. **WebView transparency and window changes:**
   - macOS: add a runtime-owned surface view below `w->view` in the content
     view; make the WebView transparent only while at least one surface
     exists, and restore the previous state when the last one is destroyed.
     Add `QuartzCore`/`Metal` to the link list only if required by the
     implementation.
   - Linux: change the window container to an overlay-like layout with a GL
     surface child and the WebView above; set RGBA visual and `app-paintable`
     only when surfaces exist; report `available: false` when no GPU/visual
     support, and keep the current box layout for all other windows.
   - Windows: implement the hosting mode chosen by the spike; add D3D11/DXGI/
     DirectComposition libraries, `WM_DPICHANGED`, and per-controller surface
     setup. If visual hosting is chosen, forward mouse/touch/pen, IME,
     focus, drag-drop and accessibility events and add regression tests for
     existing menus, drag regions and drop phases.
   - Mobile: no changes; operations remain desktop-only.

5. **Window geometry and events:** reuse `on_window_geometry` and the
   existing `window` APIs; add a PAL scale/occlusion callback only if the
   existing scale-factor queries are insufficient. Surface rects are stored
   in core in logical CSS pixels and passed to the PAL; PAL converts to
   backing pixels. Clipping and z-order are applied by the PAL.

6. **SDK and docs:** generated `surface` module plus a hand-written
   rect-tracking helper in `sdk/api/src/core.ts`; reference docs generated
   from `runtime/ops/surface.json`; update `docs/guides/modules.md` and
   `docs/reference/README.md` through the generator where applicable. Add a
   new reference sample app or extend existing apps only when implementation
   starts.

7. **Dev runtime and tooling:** the dev runtime injects the page bridge
   anyway. Surface metadata (ids, rects, visibility, backend, frame counters)
   is exposed to dev-only operations; no surface data enters release code.
   The inspector can show a surfaces list and the tests/evidence can record
   it.

## 9. Testing, observability and benchmarks

### Tests

None of these tests exist; this section is the proposed test plan for a
future implementation. The only executed spike evidence is S0a in
[experiments/native-surface/RESULTS.md](../../experiments/native-surface/RESULTS.md).

- **Unit tests against the fake PAL:**
  - policy: permission denied, origin/window scope, deny wins, cross-window
    target denied, desktop-only platform behavior, no module in minimal
    profile;
  - lifecycle: destroy on document navigation, window close, quit and
    explicit destroy; late frame submissions after destroy dropped; double
    destroy policy; duplicate id and limits;
  - geometry: clamp to window, corner radius clamp, valid rect updates,
    hidden-window pause, z order validation;
  - frame descriptor validation and fuzzing: overflow, stride, mismatched
    dimensions, byte length, unknown formats/color spaces;
  - events: `surface.lost` lossless and at most once, no events to a new
    document after navigation.
- **PAL integration tests:**
  - macOS (`test_pal_cocoa.mm` plus a new native surface test): view order
    (surface below WebView), transparency over a `CAMetalLayer`, DOM overlay
    visible above, rounded corner clipping, resize/backing change/fullscreen,
    input hits a DOM placeholder, destroy removes the view and resources.
  - Linux under Xvfb and a composited Wayland/X11 session: WebKitGTK
    transparent over `GtkGLArea` (or CPU fallback), corner clipping, resize,
    fullscreen, no-GPU capability report; existing menus and snapshots unaffected
    when no surface is used.
  - Windows hosted runner: chosen hosting mode, DComp swap chain below
    WebView2, input forwarding (mouse, touch, pen, wheel, keyboard, IME),
    drag/drop phases, accessibility, DPI/monitor move, fullscreen, menus,
    close and destroy; compare with existing tests so no regressions slip in.
- **Tooling tests:**
  - `ui.snapshot` includes a `surfaces` list with id, rect and visibility
    (dev runtime only) without pretending native pixels are DOM nodes.
  - `ui.act` works against the DOM placeholder over the surface; clicks,
    typing and drags through the placeholder do not move input to native.
  - `ui.screenshot` either composites the last presented frame with DOM
    overlays on top or returns `incomplete: true` and `surfaces: [...]` so an
    agent or visual test cannot mistake a surface-less screenshot for a
    complete one. This contract must be tested.
  - Test driver mask/recording: recording surfaces is not silently replayed
    as pixels; surface operations are mocked in hermetic mode or the run is
    marked unsupported; evidence bundles include the surface metadata and
    screenshot completeness.
- **Negative and security tests:** permission missing, remote origin and
  subframes, malformed JSON and frame headers, huge allocations, invalid
  handles, producer crash/end, GPU reset simulation, navigation race,
  close-while-presenting, window hide/show, repeated create/destroy leak
  checks under ASan/LSan, fuzz corpora for frame descriptors. Verify the
  plugin v1 baseline fixture and ABI test still pass unchanged.

### Benchmarks and observability

Add measurement cases to [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md)
when there is an implementation, not claims now:

- 1080p60 single-layer CPU upload vs shared-memory/zero-copy; 4K60 and
  four-layer 1080p60 with GPU effects (producer plus presentation).
- Frame submit CPU time, dropped frames, p50/p95/p99 frame interval,
  presentation-to-photon latency where measurable, input-to-photon latency
  for a DOM gesture triggering a new frame, memory/VRAM, idle CPU/GPU when
  hidden, and binary size delta by profile.
- Side-by-side with the WebGL2/WebCodecs baseline and with Tauri/Electron
  where comparable, following the methodology rules.

Observability: dev runtime counters (frames submitted/presented/dropped,
queue depth, backend, last error), inspector surfaces panel, log records
without pixel data, and test/evidence metadata. Release runtimes expose no
dev counters or capture endpoints.

## 10. Phased plan, gates and final decision

### Phase S0 — platform spikes (throwaway prototypes, no public API)

Each spike is recorded as an experiment with raw results under
`experiments/` following the repository experiment rules. The spike does not
need the operation registry or module.

1. **S0a macOS (first) — RUN, GATE FAILED (2026-12-15):** prove transparent
   `WKWebView` over a `CAMetalLayer` using public APIs only. Public CSS
   transparency plus `underPageBackgroundColor = clearColor` and public
   layer/window knobs still left an opaque white backing on macOS 27.0.1; a
   private `drawsBackground` KVC control worked but is rejected. Details:
   [experiments/native-surface/RESULTS.md](../../experiments/native-surface/RESULTS.md).
   **Outcome:** cross-platform requirement not met; feature rejected.
2. **S0b Linux — NOT RUN (feature rejected after S0a):** would prove
   `GtkOverlay` with `GtkGLArea` below `WebKitWebView`, RGBA visual and
   `app-paintable`, X11 composited and Wayland behavior, no-render-node
   behavior, clipping, input and `webkit_web_view_get_snapshot` limitation.
   **Gate:** a supported compositor path and honest `available` reporting;
   CPU fallback may be acceptable for CI only.
3. **S0c Windows — NOT RUN (feature rejected after S0a):** would compare
   windowed transparency, Window-to-Visual hosting (verifying whether it
   actually permits host-controlled visual interleaving) and full
   composition hosting with a DirectComposition visual below WebView2;
   measure impact on mouse, touch/pen, IME, drag/drop, focus, accessibility,
   DPI, menus and existing PAL tests.
   **Gate:** smallest acceptable hosting mode; full visual hosting needs
   maintainer acceptance and regression tests; if no mode avoids acceptable
   regressions, Windows is `E_UNSUPPORTED`.
4. **S0d data plane — NOT RUN:** would agree with the Native Extensions
   Design on CPU/shared-memory frame supply and, if pursued, an OS-handle
   transport; no app frames are possible until producer integration. **Gate:**
   no duplicate sidecar protocol; v1 plugin ABI unchanged.

### Phases S1–S4 — NOT STARTED (feature rejected)

The former plan (macOS minimum slice, Linux/Windows parity, producer
integration, optional GPU/mobile) was not started. No surface PAL, core
manager, operations, permissions, SDK helper, tooling metadata or producer
integration exists. PR #63's experimental control-plane slice was closed
without merging after the S0a gate failed.

### Out of scope for v1

Mobile, native input routing, surfaces above DOM, multiple WebViews or
per-window multi-document surfaces, native widget embedding for arbitrary
plugins, arbitrary CSS transforms/clip paths, video decode/encode/effects in
the runtime, HDR/wide-gamut, cross-window surface moving, and guaranteed
composited screenshots on every platform.

### Final decision and revisit conditions

The review questions below were settled during PR #63 before S0a was run;
after S0a failed, the feature was rejected for the current cross-platform
scope (see [ADR 0017](../decisions/0017-native-surface-presentation.md)):

1. **Product scope:** bounded optional post-1.0 capability, not a 1.0
   blocker; arbitrary plugin views, games and native widget embedding are
   rejected. The feature is now dropped in favor of WebGL2 + WebCodecs/
   WebGPU.
2. **macOS transparency:** public APIs only; S0a failed on macOS 27.0.1; no
   private `drawsBackground` KVC. Revisit only with a new ADR if Apple adds
   a public transparency API.
3. **Windows hosting (if ever revived):** smallest mode passing S0c;
   preference windowed transparent, then Window-to-Visual only if the spike
   proves host-controlled interleaving, then full composition only if
   unavoidable with input/IME/drag-drop/focus/accessibility forwarding and
   maintainer acceptance; otherwise `E_UNSUPPORTED`.
4. **Linux (if ever revived):** Wayland and composited X11 only; X11
   without a compositor returns `E_UNSUPPORTED`; no silent software fallback;
   report `available: false` with reason when compositor/RGBA/render node is
   unsupported; explicit dev/CI-only CPU backend (`gpu: false`) only if
   clearly not production-equivalent.
5. **Producer contract (if ever revived):** first slice built-in/trusted
   in-process sink plus dev-only test producer; no app frames until producer
   integration; sidecar frames through the extensions binary data plane
   (CPU/shared memory first); OS handles/future ABI v2 belong to extensions,
   not this module; ABI v1 frozen; GPU handle import post-1.0.
6. **API/tooling/release (if ever revived):** `surface`, `opt`, permissions
   `surface:read`/`surface:control`, `experimental`, `getCapabilities`
   requiring `surface:read` + window scope (not `os.supports`); screenshot
   `incomplete: true` + surface metadata/masks when surfaces exist; helper
   rect-based with documented transform/clip limitations; signed full
   runtime manifests for supported targets before promoting beyond
   experimental; minimal profile untouched.
7. **Mobile:** no mobile slice in v1; revisit iOS only after desktop S1/S2
   ship and hosts gain scaffolding, in a separate future ADR/spike.
8. **Alternatives:** a separate native preview window/fullscreen mode is a
   different feature requiring its own proposal; browser WebGL2/WebCodecs/
   WebGPU is the recommended path.
