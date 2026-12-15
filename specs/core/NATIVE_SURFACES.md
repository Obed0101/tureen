# Native Surface Presentation

Status: **Proposed** (design exploration, 2026-12-15; experimental
presentation-only slice implemented). The decision is in
[ADR 0017](../decisions/0017-native-surface-presentation.md); the ADR stays
Proposed until a platform passes its transparency gate.

Implementation status on 2026-12-15:

- The optional `surface` module (`opt`, full profile and dev runtime), its
  PAL interface, core manager, generated SDK/reference docs and tests exist in
  [`runtime/ops/surface.json`](../../runtime/ops/surface.json),
  [`surface.h`](../../runtime/src/core/surface.h),
  [`surface_module.cpp`](../../runtime/src/modules/surface_module.cpp),
  [`pal_surface.h`](../../runtime/include/tureen/pal_surface.h) and
  [`pal_surface.mm`](../../runtime/src/pal/macos/pal_surface.mm).
- This is an **experimental, presentation-only slice**: **no application can
  supply its own frames yet**. A trusted in-process CPU sink
  (`SurfaceManager::submit_cpu()`, installed on `Runtime` by the module) and a dev-runtime-only test pattern
  producer exist for presentation validation; producer integration has not
  started and page JavaScript never supplies pixels or handles.
- **S0a macOS failed** the public-API transparency gate on macOS 27.0.1
  ([experiment](../../experiments/native-surface/RESULTS.md)), so macOS reports
  `available: false` with reason `public-api-transparency-unavailable` and
  returns `E_UNSUPPORTED`. Linux and Windows wait on S0b and S0c and report
  `available: false` with their pending-spike reason. Only the deterministic
  fake PAL presents in unit tests.
- Minimal profile does not register surface operations or link the surface
  manager/PAL implementation (verified by symbol check: only a generic
  `shared_ptr` slot remains in the minimal runtime). Signed full runtime
  manifests for supported targets are not published yet (section 6).

This document explores whether Tureen can present **app-rendered native GPU
frames inside a window's WebView**, composited with DOM content, and what a
small, reusable API for it would look like. It is motivated by a video editor
built with Tureen, but it is not editor-specific.

## Settled decisions (2026-12-15)

These decisions settle the review of PR #63 and govern the implementation:

1. **Product scope:** a bounded optional capability, post-1.0, not a 1.0
   blocker. Design and S0 spikes may proceed now; the minimal profile stays
   unchanged. Arbitrary plugin views, games or native widget embedding are
   explicitly rejected. This is a bounded window-presentation layer for
   media/editors and similar apps, not an editor-only API.
2. **macOS transparency:** public APIs only. No `drawsBackground`-style KVC
   or undocumented internals. S0a failed on macOS 27.0.1, so macOS returns
   `E_UNSUPPORTED` and WebGL2 + WebCodecs stays the baseline; revisit with a
   separate ADR/spike.
3. **Windows hosting:** choose the smallest mode that passes S0c; preference
   is windowed transparent, then Window-to-Visual, then full composition
   hosting only if unavoidable. The S0c spike must verify that
   Window-to-Visual actually allows host-controlled visual interleaving; if
   it does not, the real choice is windowed transparent versus full
   composition hosting. Full visual hosting requires forwarding mouse,
   touch/pen, IME, drag/drop, focus and accessibility with maintainer
   acceptance and regression tests. If no mode avoids unacceptable
   regressions, Windows returns `E_UNSUPPORTED`.
4. **Linux:** support Wayland and composited X11; X11 without a compositor
   returns `E_UNSUPPORTED`. No silent software fallback. Report
   `available: false` with a reason when the compositor, RGBA visual or
   render node is unsupported. An explicit dev/CI-only CPU backend
   (`gpu: false`) is acceptable only if clearly not production-equivalent.
   S0b must still prove WebKitGTK transparency/overlay behavior.
5. **Producer contract:** the first slice is a built-in/trusted in-process
   sink plus a dev-only test producer; **no app can supply its own frames
   until producer integration**. Sidecar frames go through the extensions
   binary data plane (CPU/shared memory first); OS-handle transport belongs
   to the extensions design and/or a future additive plugin ABI v2, not this
   module. ABI v1 stays frozen. Coordinate frame header, backpressure and
   cancellation semantics with extensions early so surface adds an adapter,
   not a second protocol. GPU handle import is post-1.0.
6. **API naming/tier:** keep `surface`, tier `opt` (full profile + dev
   runtime), permissions `surface:read`/`surface:control`, stability
   `experimental`, and `surface.getCapabilities()`. `surface.getCapabilities`
   requires `surface:read` and the window scope (it is not always callable).
   `os.supports("surface.create")` remains the compiled platform-table check
   only; apps use `getCapabilities()` and fall back on denied/unsupported.
7. **Tooling:** for v1, `incomplete: true` plus `surfaces` metadata is the
   hard contract for `ui.screenshot` whenever surfaces are present;
   compositing screenshots into `ui.screenshot` is an optional platform
   follow-up. Never return an unflagged WebView-only PNG. Snapshot and
   evidence bundles include surface metadata and visual-test masks;
   `ui.act` targets the DOM placeholder; dev-only frame capture is later
   under existing redaction rules.
8. **Release profiles:** prototype in the dev runtime and locally built full
   runtime; before promoting `surface` beyond experimental, publish signed
   full runtime manifests for supported targets (especially macOS). Minimal
   stays untouched; measure binary/framework size delta in full. Current
   release tooling stages an unsigned candidate with origin manifests for
   `linux-x64` minimal+full and `macos-<arch>` minimal only
   ([`release_prepare.py`](../../runtime/ci/release_prepare.py)); publishing
   is manual and no release origin is configured yet.
9. **SDK helper:** start with the hand-written DOM-element tracking helper
   in `@tureen/api` ([`core.ts`](../../sdk/api/src/core.ts)); keep the runtime
   API rect-based. It handles `getBoundingClientRect`, scroll/resize
   listeners and axis-aligned clipping ancestors; no arbitrary transforms,
   rounded ancestor clipping or `clip-path` in v1. Revisit declarative
   binding only if real apps need it.
10. **Mobile:** no mobile slice in v1; keep mobile on WebGL2 + WebCodecs.
    Revisit iOS `CAMetalLayer` only after desktop S1/S2 ship and mobile hosts
    have required scaffolding, as a separate future ADR/spike.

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

V1 is **desktop only**: `macos`, `linux` and `windows`. iOS and Android return
`E_UNSUPPORTED` because their hosts are single full-screen minimal scaffolds
and do not expose the required window, module or binary-channel surface yet
(**VERIFIED (source)**: [`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm),
[`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java),
[`host.cpp`](../../runtime/src/pal/android/host.cpp)).

The minimum viable slice is:

1. one optional built-in `surface` module and one PAL surface interface;
2. one window, up to a small number of surfaces per window;
3. a trusted in-process CPU frame sink plus a dev-only test producer; no app
   frame source until the later producer-integration phase;
4. logical rectangle, uniform rounded-corner clip, z-order within the
   surface stack, visibility and destroy;
5. permission and window scope, destruction on document change, window
   close and quit;
6. a developer-runtime capability report, snapshot metadata/masks and an
   explicit screenshot completeness field.

Platform priority and current state:

- **macOS (first spike, failed gate):** S0a found that public APIs do not make
  `WKWebView` composite transparently over a sibling `CAMetalLayer` on macOS
  27.0.1 ([experiment](../../experiments/native-surface/RESULTS.md)). Per the
  settled public-APIs-only decision, macOS returns `E_UNSUPPORTED` and
  `available: false`; a private KVC is never used. A future public-API path
  needs a separate ADR and spike.
- **Linux (second, S0b pending):** Wayland and composited X11 are the
  supported target paths; X11 without a compositor returns `E_UNSUPPORTED`.
  No silent software fallback: report `available: false` with a reason when
  the compositor, RGBA visual or render node is unsupported. An explicit
  dev/CI-only CPU backend (`gpu: false`) is acceptable if clearly marked as
  not production-equivalent. S0b must still prove WebKitGTK transparency
  over the surface layer. Until then the runtime reports
  `linux-compositor-spike-pending`.
- **Windows (third, S0c pending):** gate on the smallest hosting mode that
  passes S0c: windowed transparent first, then Window-to-Visual, then full
  composition hosting only if unavoidable. The spike must verify whether
  Window-to-Visual permits host-controlled visual interleaving; if not, the
  choice is windowed transparent versus full composition hosting. Full
  visual hosting requires forwarding mouse/touch/pen, IME, drag/drop, focus
  and accessibility plus maintainer acceptance and regression tests; if no
  mode avoids unacceptable regressions, Windows returns `E_UNSUPPORTED`.
  Until then the runtime reports `windows-hosting-spike-pending`.
- **Mobile:** no slice in v1. Keep mobile apps on WebGL2 + WebCodecs; revisit
  iOS `CAMetalLayer` only after desktop S1/S2 ship and the mobile hosts have
  the required scaffolding, as a separate future ADR/spike.

Every absent platform or backend returns `E_UNSUPPORTED`; there is no
silent DOM fallback. `surface.getCapabilities()` reports `available: false`
with a stable `reason` so apps fall back deterministically. The baseline
remains **WebGL2 + WebCodecs inside the WebView**. An app should measure that
path before adding a native producer. Tureen should not promise native
surfaces to replace web rendering generally. The current first slice is
presentation-only validation with a dev-only test producer: **no application
can supply its own frames until producer integration**, and the module stays
experimental/dev-first until a concrete producer path exists.

## 2. Platform feasibility

### 2.1 Current embedding mechanics (source)

| Target | Current PAL structure | Source |
|---|---|---|
| macOS | `NSWindow` with a plain `NSView` content view; `TureenWebView` (a `WKWebView`) fills it with autoresizing. `underPageBackgroundColor` is set only when `backgroundColor` is given. No transparency switch, Metal or `CAMetalLayer` exists; `pal_surface.mm` reports unavailable after S0a failed. | [`pal_cocoa.mm`](../../runtime/src/pal/macos/pal_cocoa.mm), [`pal_surface.mm`](../../runtime/src/pal/macos/pal_surface.mm) |
| Linux | `GtkWindow` contains a vertical `GtkBox` with optional menu bar above a `WebKitWebView`. `webkit_web_view_set_background_color` is called only when `backgroundColor` is given; the PAL does not set an RGBA visual or `app-paintable`. Without a usable DRM render node, the PAL sets WebKit's hardware acceleration policy to `NEVER` and, on X11, `WEBKIT_DISABLE_DMABUF_RENDERER=1`. Surface support is a reporting stub until S0b passes. | [`pal_gtk.cpp`](../../runtime/src/pal/linux/pal_gtk.cpp), [`pal_gtk_memory.cpp`](../../runtime/src/pal/linux/pal_gtk_memory.cpp) |
| Windows | Win32 `TureenWindow` with a windowed WebView2 controller (`CreateCoreWebView2Controller`). `WM_SIZE` sets controller bounds to the full client rectangle. `DefaultBackgroundColor` is set only when `backgroundColor` is given. No composition controller, DirectComposition, D3D or DXGI code exists. `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)` is set; there is no `WM_DPICHANGED` handler. Surface support is a reporting stub until S0c passes. | [`pal_win.cpp`](../../runtime/src/pal/windows/pal_win.cpp) |
| iOS | One full-screen `UIWindow`; a `UIViewController` whose view is the `WKWebView`. Desktop window operations and snapshots return `E_UNSUPPORTED`. | [`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm) |
| Android | One Activity; `setContentView(view)` with one full-screen `WebView`; AndroidX WebKit bridge; no byte channel; modules are core only and `modules` settings must be null. Snapshot and eval are unsupported. | [`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java), [`host.cpp`](../../runtime/src/pal/android/host.cpp) |

The PAL exposes windows/WebViews, scheme requests, messages, snapshots and
standard-module services ([`pal.h`](../../runtime/include/tureen/pal.h),
[`pal_modules.h`](../../runtime/include/tureen/pal_modules.h)), plus the new
internal surface interface ([`pal_surface.h`](../../runtime/include/tureen/pal_surface.h)).
Only the fake test PAL currently implements it as available; macOS, Linux and
Windows report `available: false` with a stable reason until their gates pass
(**VERIFIED (source)**). There is no texture, view-embedding or OS-handle
frame-sharing ABI.

### 2.2 Transparency, z-order, clipping, input and DPI

| Target | Proposed mechanism and known constraints | Evidence |
|---|---|---|
| macOS | Would insert a layer-backed `NSView` with a `CAMetalLayer` below the `WKWebView`; AppKit view order gives surfaces below DOM and `CALayer.cornerRadius`/`masksToBounds` provide clipping. **Gate result: FAILED.** S0a showed that public CSS transparency plus `underPageBackgroundColor = clearColor` (and public layer/window knobs) still draws an opaque white `WKWebView` backing over the sibling `CAMetalLayer` on macOS 27.0.1; a private `drawsBackground` KVC is not acceptable and is not used ([experiment](../../experiments/native-surface/RESULTS.md)). macOS returns `available: false` (`public-api-transparency-unavailable`) and `E_UNSUPPORTED`; revisit only with a separate ADR. | **VERIFIED (source)** [`pal_cocoa.mm`](../../runtime/src/pal/macos/pal_cocoa.mm), [`pal_surface.mm`](../../runtime/src/pal/macos/pal_surface.mm); **VERIFIED (experiment)** [S0a RESULTS](../../experiments/native-surface/RESULTS.md); **VERIFIED (doc)** [underPageBackgroundColor](https://developer.apple.com/documentation/webkit/wkwebview/underpagebackgroundcolor), [CAMetalLayer](https://developer.apple.com/documentation/quartzcore/cametallayer) |
| Linux | Replace the box layout with a `GtkOverlay` or equivalent: a `GtkGLArea` as the main child and the `WebKitWebView` as the overlay child on top. GTK 3 overlay children can be positioned per child; `GtkGLArea` has an alpha framebuffer (`has-alpha`) and its own `GdkGLContext`. WebKitGTK documents that `webkit_web_view_set_background_color` only works when the parent window has an RGBA visual and `app-paintable`, and that page CSS background takes precedence. X11 without a compositor has no RGBA visual; Wayland is normally composited; whether `WebKitWebView`'s own `GdkWindow` composites transparently over the GL child is **UNVERIFIED**. With no render node the current PAL disables WebKit acceleration; a native GL surface would also be software or must report unavailable. Input stays with the overlaid WebView. | **VERIFIED (source)** [`pal_gtk.cpp`](../../runtime/src/pal/linux/pal_gtk.cpp), [`pal_gtk_memory.cpp`](../../runtime/src/pal/linux/pal_gtk_memory.cpp); **VERIFIED (doc)** [WebKitGTK background color](https://webkitgtk.org/reference/webkit2gtk/stable/method.WebView.set_background_color.html), [GtkOverlay](https://docs.gtk.org/gtk3/class.Overlay.html), [GtkGLArea](https://docs.gtk.org/gtk3/class.GLArea.html) |
| Windows | Gate pending S0c. Preference: windowed transparent, then Window-to-Visual, then full composition hosting only if unavoidable. Windowed WebView2 is a child HWND and cannot be interleaved with native visuals in the same window; `DefaultBackgroundColor` supports only alpha 0 or 255 and whether a native DirectComposition visual or child window beneath a windowed controller shows through is **UNVERIFIED**. The spike must verify whether Window-to-Visual (output hosted in a visual inside an HWND with windowed APIs) actually permits host-controlled visual interleaving; if not, the real choice is windowed transparent versus full composition hosting. Full visual hosting (`ICoreWebView2CompositionController::put_RootVisualTarget`) requires forwarding mouse, touch/pen, IME, drag/drop, focus and accessibility (`SendMouseInput`, `SendPointerInput`), changing PAL plumbing and needing maintainer acceptance plus regression tests; if no mode avoids unacceptable regressions, Windows returns `E_UNSUPPORTED`. | **VERIFIED (source)** [`pal_win.cpp`](../../runtime/src/pal/windows/pal_win.cpp); **VERIFIED (doc)** [Windowed vs visual hosting](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/windowed-vs-visual-hosting), [DefaultBackgroundColor](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2controller2), [CompositionController](https://learn.microsoft.com/en-us/microsoft-edge/webview2/reference/win32/icorewebview2compositioncontroller), [DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal) |
| iOS | Put a `UIView`/`CAMetalLayer` beneath the `WKWebView` in a container view controller. `UIView.isOpaque`, `backgroundColor` and `scrollView.backgroundColor` are public knobs, but transparent `WKWebView` over a Metal layer is **UNVERIFIED**. Input stays with `WKWebView`. Layers clip with corner radius and masks. Not in v1. | **VERIFIED (source)** [`pal_ios.mm`](../../runtime/src/pal/ios/pal_ios.mm); **UNVERIFIED** transparency |
| Android | A `FrameLayout` with `TextureView` or `SurfaceView` beneath a transparent `WebView`. Android documents that `TextureView` supports alpha, rotation and clipping but copies internally and is slower; `SurfaceView` punches a hole and is more efficient but has composition-order and alpha constraints (arbitrary alpha only from API 34). WebView transparency under hardware acceleration is **UNVERIFIED**. Not in v1. | **VERIFIED (source)** [`Host.java`](../../runtime/android/src/main/java/dev/tureen/host/Host.java); **VERIFIED (doc)** [TextureView](https://developer.android.com/reference/android/view/TextureView), [SurfaceView](https://developer.android.com/reference/android/view/SurfaceView) |

Common geometry rules for the desktop implementation:

- **Coordinates:** `rect` is in CSS logical pixels relative to the WebView
  viewport's top-left corner. On macOS and Windows the WebView fills the
  content area when page zoom is 100% (Tureen does not expose page zoom). On
  **Linux** the WebView viewport sits below the GTK menu bar when a menu bar
  exists, so `rect` is **not** simply the window content area without an
  offset: the surface container must share the WebView region and coordinate
  space (or subtract the menu-bar allocation and clip to the remaining
  area), and a `GtkOverlay` needs explicit positioning through
  `get-child-position`/container layout rather than relying on margins or
  alignment assumptions. The PAL converts logical coordinates to backing
  pixels using the window's current scale factor; the producer's frame size is
  independent and is stretched to the rect. The runtime clips the rect to the
  window content bounds, never an error for partial off-screen or scrolled
  positions. The implemented core manager stores the requested rectangle and
  recomputes the clipped effective rectangle on create, `surface.setRect` and
  window geometry changes; the fake PAL records the effective rectangle.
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
  DOM accessibility tree and the existing DOM snapshot. The v1 hard contract
  is implemented in `tureen-dev-runtime`: whenever surfaces are present,
  `ui.screenshot` returns `incomplete: true` with `surfaces` metadata and
  `visualMasks`; it never returns an unflagged WebView-only PNG. Snapshots
  include the same metadata and masks, and evidence bundles record them.
  `ui.act` continues to target the DOM placeholder. Dev-only frame capture is
  a later follow-up under existing redaction rules. Compositing surface
  pixels into `ui.screenshot` is an optional platform follow-up.

Lifecycle, fullscreen and tooling status per target:

| Target | Window/fullscreen and lifecycle | Snapshot and test tooling | GPU sharing |
|---|---|---|---|
| macOS | `NSWindow` fullscreen supported and queried; `on_close`/`on_document` callbacks exist and core destroys surfaces on document change/close/geometry. S0a failed public-API transparency; PAL reports unavailable and creates nothing. | PAL snapshot `E_UNSUPPORTED`; dev loop exists on macOS CLI tests but screenshots are Linux-only in this phase (**VERIFIED (source)**). | Metal/`CAMetalLayer`; IOSurface cross-process documented, no handle channel in Tureen. Not enabled on macOS. |
| Linux | GTK fullscreen state query; destroy/configure callbacks; core cleanup hooks exist; S0b pending, PAL reports unavailable. | WebView-only snapshot implemented; dev bridge/semantic UI/screenshots work (Linux **VERIFIED**); `ui.screenshot` adds `incomplete: true` when surfaces are present. | GL/EGL/`GtkGLArea`; DMA-BUF cross-process fd requires a handle channel; no-render-node hosts disable acceleration. |
| Windows | `WM_SIZE`/`WM_MOVE`/`WM_CLOSE` exist; no fullscreen query and no `WM_DPICHANGED`; core cleanup hooks exist; S0c pending, PAL reports unavailable. | PAL snapshot and dev screenshots `E_UNSUPPORTED`; dev loop exists on hosted runner with limitations (**VERIFIED (source)**). | DXGI shared textures/DirectComposition; NT handle requires a handle channel; hosting mode unverified. |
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
implementation does not depend on the plugin loader or the extensions binary
plane: the trusted in-process CPU sink plus a dev-only test producer is the
presentation-only validation slice. **No app can supply its own frames until
producer integration**; the surface module stays experimental/dev-first and
is not positioned as ready for app frame use. GPU handle import is post-1.0.

## 4. API and protocol

The definitions are in [`runtime/ops/surface.json`](../../runtime/ops/surface.json)
and generate the native tables, [`sdk/api/src/surface.ts`](../../sdk/api/src/surface.ts),
[`docs/reference/surface.md`](../../docs/reference/surface.md) and
`docs/reference/operations.json`. Names follow
[API_DESIGN](API_DESIGN.md#naming). This is an experimental,
presentation-only first slice: **no app can supply frames until producer
integration**, and the module stays experimental/dev-first until a concrete
producer path exists.

### Module and permissions

Module `surface`, tier `opt` (full profile and dev runtime), desktop
platforms only (`linux`, `windows`, `macos`), `stability: experimental`.

| Permission | Meaning |
|---|---|
| `surface:read` | Query surface backend capabilities and list surfaces in the calling window. |
| `surface:control` | Create, place, show, hide, reorder and destroy surfaces owned by the calling window. |

No default capability grants either permission. Operations accept the
optional target `window` label like `window.*`, defaulting to the calling
window, and use the `window` value scope so capabilities constrain labels
and origins. `surface.getCapabilities` requires `surface:read` and the
window scope; it is **not** always callable. A surface belongs to the calling
window and document; there is no cross-window attach or surface transfer in
v1.

### Operations

| Operation | Parameters | Result | Notes |
|---|---|---|---|
| `surface.getCapabilities` | `{ window? }` | `{ available, reason?, backends, formats, colorSpaces, maxSurfaces, maxWidth, maxHeight, cornerRadius }` | Requires `surface:read` and window scope. `available` is false when the platform, compositor or build profile cannot present; `reason` names the stable reason. `backends` entries have `name`, `gpu`, `cpuFrames`, `gpuImport` (0 in v1), `transparent`. `cornerRadius` is a boolean for uniform rounded clipping support. |
| `surface.list` | `{ window? }` | array of `{ id, rect, pixelWidth, pixelHeight, visible, z, cornerRadius, hasFrame }` | Only surfaces of the target window. No pixels are returned. `rect` is the effective clipped logical rectangle. |
| `surface.create` | `{ id, window?, width, height, rect, cornerRadius?, pixelFormat?, colorSpace?, visible?, z? }` | `{ id }` | `id` is a per-window label (`[a-z0-9_-]{1,64}`); duplicate is `E_ALREADY_EXISTS`. `width`/`height` are frame pixels (1–16384, total area at most 33,554,432 pixels); `rect` is `{x,y,width,height}` in logical CSS pixels; `cornerRadius` defaults to 0; `pixelFormat` is `bgra8` or `rgba8` (premultiplied alpha); `colorSpace` is `srgb`; `z` is -64..64 and defaults to 0; `visible` defaults to true. Returns `E_UNSUPPORTED` when capabilities are unavailable. |
| `surface.setRect` | `{ id, window?, rect, cornerRadius? }` | `null` | Replaces logical rectangle and optionally radius. The runtime clips to the window content bounds; it does not know DOM layout. |
| `surface.setVisible` | `{ id, window?, visible }` | `null` | Hiding releases no producer; it stops presentation and pauses frame consumption. |
| `surface.setZOrder` | `{ id, window?, z }` | `null` | `z` in -64..64; order is among surfaces only, never relative to DOM. |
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
  the owning window. The event name follows the registry event format
  (`module.name`). It is lossless: it is not coalesced, a second loss for
  the same surface is not emitted, and a page cannot spoof it through
  `event.emit`. The page should fall back to its DOM or WebGL path on this
  event. The first slice implements the internal `mark_lost` path and tests
  it; no producer path emits it in production yet.
- No `scale-changed` event is defined in v1; normal DOM resize/media queries
  notify the page, and the runtime recomputes clipped geometry on window
  geometry changes.

### TypeScript shape

```ts
import { surface, trackSurfaceElement } from "@tureen/api";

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
  // Hand-written DOM helper in @tureen/api (rect-based runtime API):
  const stop = trackSurfaceElement("preview", document.querySelector("#preview")!, { cornerRadius: 8 });
  // Later: stop(); await surface.destroy({ id: "preview" }); off();
}
```

The generated SDK calls are typed from the operation definitions. The
hand-written helpers `measureSurfaceRect`, `intersectSurfaceRects` and
`trackSurfaceElement` in [`sdk/api/src/core.ts`](../../sdk/api/src/core.ts)
handle `getBoundingClientRect`, viewport clipping, axis-aligned clipping
ancestors, scroll/resize listeners and `ResizeObserver`, and emit
`surface.setRect`/`surface.setVisible` calls. They do not handle arbitrary
CSS transforms, rounded ancestor clipping or `clip-path`; that is documented
for v1. A declarative binding is revisited only if real apps need it. The
helper has no security role.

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

### Producer-side (native) interface

This interface is internal to the runtime and trusted native producers; it
is not exposed to page JavaScript and no application can supply frames until
producer integration. The first slice implements the PAL contract in
[`pal_surface.h`](../../runtime/include/tureen/pal_surface.h) and the core
sink (`Runtime::surface_manager()->submit_cpu(...)` in full/dev builds)
in [`surface.h`](../../runtime/src/core/surface.h):

```c
typedef struct tureen_surface_rect {
  double x, y;          /* logical CSS pixels from the WebView viewport */
  double width, height;
} tureen_surface_rect;

typedef struct tureen_surface_frame_desc {
  int width, height, stride, format, color_space;
  uint64_t sequence;     /* monotonically increasing per producer */
  uint64_t timestamp_ns; /* presentation time hint; 0 = now */
} tureen_surface_frame_desc;

/* Trusted in-process producer, main thread in the first slice. Validates
 * dimensions/stride/format/byte length before the PAL call; pixels are only
 * valid during the call and must be copied/uploaded by the PAL. */
tureen_status tureen_pal_surface_submit_cpu(tureen_surface *s,
                                            const tureen_surface_frame_desc *f,
                                            const uint8_t *pixels, size_t len);
```

The core validates `width`/`height` against the surface, `format`/`color_space`
against the surface, `stride >= width * 4`, exact `stride * height` byte
length and overflow before calling the PAL. The dev-runtime-only
[`surface_test_producer.cpp`](../../runtime/apps/devruntime/surface_test_producer.cpp)
fills visible surfaces with an animated CPU test pattern when
`TUREEN_DEV_SURFACE_TEST` is set; it is not linked into release runtimes.

A future GPU-handle submission has a platform-tagged descriptor (IOSurface
reference, DMA-BUF fd plus modifier and fence, DXGI shared handle plus keyed
mutex/fence) and is available only behind a trusted handle channel. The
latest-wins bounded queue, presentation threading and pacing policy in section
5 belong to producer integration; the first slice is a synchronous main-thread
sink for presentation validation. Page operations never reach this interface.

## 5. Native data plane and GPU sharing

### Control plane, frame data plane, presentation

These are separate contracts:

- **Control plane:** JSON operations in the registry, validated and
  authorized by the policy engine; events back to the page. Only geometry,
  visibility and lifecycle, no pixels. First slice: implemented in
  `surface_module.cpp`; page JavaScript never supplies frames.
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
- **Presentation threaded (producer integration phase):** CPU copies and GPU
  uploads happen off the main thread where the platform allows; only
  layer/present calls that require the UI thread run there. The first slice's
  CPU sink is main-thread only so tests and the dev-only test producer stay
  deterministic; this is not the final producer/thread contract.
- **Visibility/occlusion:** hidden, minimized or fully occluded windows pause
  consumption; the producer sees backpressure (`E_BUSY`/paused) instead of
  queue growth. `surface.lost` is not emitted for a paused window. In the
  first slice the dev test producer skips hidden surfaces; the queue and
  backpressure path arrives with producer integration.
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
  stale GPU resources. The first slice tests `mark_lost` against the fake PAL;
  platform loss signals arrive with each platform backend.
- **Cleanup order:** remove from the layer hierarchy, stop presentation,
  cancel pending frames, release GPU textures/handles, close OS handles, then
  free the surface record. Destruction is idempotent internally; a second
  page `destroy` returns `E_NOT_FOUND`.

### Security

- **Capability gate:** `surface:read`/`surface:control` are ordinary
  permissions with window and origin scopes; deny rules win; sub-frames get
  no IPC as today. `surface.getCapabilities` requires `surface:read` and the
  window scope; it is not always callable, and `os.supports` remains the
  compiled platform-table check only. Creating a surface for another window
  needs that window label in scope and the same origin/capability rules.
- **No page handles or pixels:** the page can only set geometry and
  visibility of surfaces in its own window. It cannot pass pointers, file
  descriptors, shared handles or arbitrary buffers. **No app can supply its
  own frames until producer integration**; the first slice has only a
  trusted in-process CPU sink and a dev-runtime-only test producer. Page
  operations never reach the sink.
- **Producer trust:** built-in producers and in-process plugins run with the
  app's privileges, like plugins today. Sidecar producers are the isolation
  boundary; their frames are untrusted data and must pass descriptor,
  dimension, stride, format, size and handle-type validation before upload or
  import. Never accept a path or handle value from JSON. Sidecar frames go
  through the extensions binary data plane, not a second surface protocol;
  OS-handle transport belongs to that design and future plugin ABI v2.
- **No pixel exfiltration:** existing DOM APIs cannot read the native layer.
  The WebView snapshot does not read it. Developer-only frame capture, if
  added, is restricted to the dev runtime and subject to the same redaction
  rules as screenshots.
- **Resource limits:** per-window surface cap 8, dimension cap 16384,
  total pixel area cap 33,554,432, z range -64..64, clamped corner radius
  and exact frame stride/byte-length/overflow validation; lifecycle events
  are lossless and at most once per surface loss. Failures return `E_LIMIT`
  or `E_INVALID_ARGUMENT`, never allocate unbounded memory. A bounded frame
  queue and backpressure counters arrive with producer integration; the
  first slice copies/validates a single synchronous CPU frame.
- **C++ boundary:** frame descriptors and PAL calls are validated in core;
  PAL implementations validate again before platform calls. A malicious page
  can hide or move a surface but cannot make the runtime read or write memory
  outside the surface's own resources. Frame-descriptor fuzzing, ASan/UBSan
  runs and platform state-transition tests remain follow-up work; the
  present unit tests cover validation and fake-PAL transitions.

### Failure isolation

- A sidecar crash cannot crash the runtime; the surface is detached and the
  page gets `surface.lost`.
- An in-process plugin or runtime bug is not sandboxed; the whole app can
  crash, as with native plugins today. This is documented, not hidden.
- A hung producer stops advancing frames; presentation keeps the last frame
  or clears if none, input and DOM remain responsive. Frame submission must
  never block the UI thread indefinitely in the producer integration phase;
  the first slice's synchronous main-thread test sink is not the final
  producer contract.
- A renderer GPU process crash on the WebView side is handled by the WebView
  engine today; surface resources are independent and must be revalidated or
  marked lost if the window's WebView is replaced.

### Packaging, signing and platform limits

- The module is built into the optional `opt` tier (full profile and dev
  runtime). The **minimal profile is untouched**: it registers no surface
  operations and does not link `surface.cpp`/the PAL backend
  ([ADR 0010](../decisions/0010-module-settings-and-session-grants.md)). It
  adds no bundled third-party graphics library. Current release tooling is
  honest about the gap: `.github/workflows/release.yml` only stages an
  unsigned release candidate plus draft packaging, and
  [`runtime/ci/release_prepare.py`](../../runtime/ci/release_prepare.py)
  builds origin manifests for `linux-x64` minimal+full and
  `macos-<arch>` minimal only; publishing is manual and no release origin is
  configured. Before promoting `surface` beyond experimental, publish signed
  full runtime manifests for every supported target (especially macOS); the
  minimal profile stays untouched. Current backends link no new framework
  because macOS/Linux/Windows report unavailable; future accepted backends
  add `Metal`/`QuartzCore` on macOS, `d3d11`/`dxgi`/`dcomp` on Windows or
  system GTK/GL/EGL on Linux (**UNVERIFIED** binary size impact; measure the
  full-profile delta).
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

This capability is **independent enough to proceed as a built-in module**
but shares the extensions operation model and should use its binary data
plane for sidecar frames. The control plane, core manager, PAL interface,
lifecycle, policy and tooling contract are already implemented as a built-in
module without waiting for extensions; **producer integration** (sidecar or
third-party frames) waits for the extensions data-plane contract.

- **Do not wait for extensions to build the control plane or run the
  compositing spike.** Surface operations are normal registry operations.
  Geometry, lifecycle, permissions and the tooling contract do not need a
  plugin loader or a sidecar protocol.
- **Do wait for the extensions design before defining the public frame
  source API for sidecars or third-party native code.** The sidecar-first
  design owns the extension manifest/loader, operation dispatch for
  extensions and the binary data plane. This document defines the runtime
  sink's needs: frame header (width, height, stride, format, color space,
  sequence, timestamp), latest-wins flow control, cancellation, bounded
  queues, and optional platform handle transfer. The extensions data plane
  should carry CPU/shared-memory frames first and, if adopted, a negotiated
  OS-handle transport; surface code should implement an adapter, not a
  competing transport. Coordinate frame header, backpressure and
  cancellation semantics with extensions early. **No app can supply frames
  until this integration.**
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

Current status after the first presentation-only slice (macOS S0a gate
failed; Linux S0b/Windows S0c pending):

1. **Platform interface (implemented):**
   `runtime/include/tureen/pal_surface.h` defines capabilities, create,
   set_rect/set_visible/set_z, submit_cpu and destroy with the same rules as
   `pal.h`: main thread, `TUREEN_UNSUPPORTED` for unavailable platforms,
   opaque handles and validated descriptors. `pal_surface.mm` on macOS
   reports `available: false` (`public-api-transparency-unavailable`) and
   creates nothing; `pal_surface_unsupported.cpp` reports
   `linux-compositor-spike-pending`, `windows-hosting-spike-pending` or
   `mobile-unsupported`; `tests/fake_pal_surface.cpp` is the available test
   backend. Platform PAL callbacks for occlusion/scale/backend loss are not
   defined yet.
2. **Core surface manager (implemented):**
   `runtime/src/core/surface.h/.cpp` owns the per-window map, limits
   (8 surfaces, 16384 max dimension, 33,554,432 pixel area, z -64..64),
   clipped effective rectangles, rounded-radius clamping, frame descriptor
   validation, `submit_cpu` and `mark_lost`. It is wired into
   [`runtime.cpp`](../../runtime/src/core/runtime.cpp) at `handle_document`,
   `handle_close`, `handle_window_geometry`, `set_window_size` and runtime
   teardown; no new IPC message kind is needed. Frame queues/threaded
   producer uploads and the extensions adapter are future producer
   integration work.
3. **Module and ops (implemented):**
   [`runtime/ops/surface.json`](../../runtime/ops/surface.json) defines
   operations, permissions, platforms and `surface.lost`; `tureen-opgen`
   generates the native tables, SDK module, reference docs and
   `operations.json`. Handlers live in
   [`surface_module.cpp`](../../runtime/src/modules/surface_module.cpp),
   registered only for `Profile::Full`; `surface:read`/`surface:control`
   flow through the existing policy engine, and `getCapabilities` requires
   `surface:read` plus the window scope.
4. **WebView transparency and window changes (pending platform gates):**
   - macOS: implementing a runtime-owned surface view below `w->view` is
     blocked until a public-API transparency path exists; S0a failed and the
     private KVC route is rejected. Keep `E_UNSUPPORTED` until a separate
     ADR/spike.
   - Linux: change the container to `GtkOverlay` with a GL surface child
     and the WebView above, sharing the WebView region/coordinate space
     (menu bar offset handled explicitly; `get-child-position`/container
     layout, not margin assumptions), set RGBA visual/`app-paintable` only
     when needed, and report `available: false` with a reason when the
     compositor, RGBA visual or render node is unsupported. S0b must prove
     it first; an explicit dev/CI CPU backend must be marked
     `gpu: false`/not production-equivalent.
   - Windows: implement the S0c-chosen hosting mode only after the spike
     verifies its interleaving/input/accessibility behavior; full visual
     hosting requires mouse/touch/pen, IME, drag/drop, focus and
     accessibility forwarding plus maintainer acceptance and regression
     tests.
   - Mobile: no changes; operations remain desktop-only and mobile stays on
     WebGL2/WebCodecs.
5. **Window geometry and events (implemented core side):** core clips and
   updates surfaces on `handle_window_geometry` and `set_window_size`; PAL
   converts logical CSS pixels to backing pixels. Platform scale/occlusion
   notifications and hidden-window backpressure remain with each platform
   backend.
6. **SDK and docs (implemented):** generated
   [`sdk/api/src/surface.ts`](../../sdk/api/src/surface.ts) plus hand-written
   `measureSurfaceRect`, `intersectSurfaceRects` and `trackSurfaceElement`
   in [`sdk/api/src/core.ts`](../../sdk/api/src/core.ts); reference docs
   generated from `runtime/ops/surface.json`. A declarative binding is not
   added; revisit only if real apps need it.
7. **Dev runtime and tooling (implemented contract):** `tureen-dev-runtime`
   adds `surfaces` and `visualMasks` to `ui.snapshot`/`ui.find`/`ui.waitFor`,
   adds `incomplete`/`surfaces`/`visualMasks` to `ui.screenshot` (hard
   contract: never an unflagged WebView-only PNG when surfaces exist), and
   CLI/MCP/evidence preserve them; `TUREEN_DEV_SURFACE_TEST=1` starts the
   dev-only CPU test producer
   ([`surface_test_producer.cpp`](../../runtime/apps/devruntime/surface_test_producer.cpp)).
   The inspector surfaces panel and dev-only frame capture are follow-ups.
   No surface pixels enter release code.

## 9. Testing, observability and benchmarks

### Tests implemented in the first slice

- **Unit tests against the fake PAL:** [`test_surface.cpp`](../../runtime/tests/test_surface.cpp)
  covers `surface:read`/`surface:control` permission denials (including the
  `getCapabilities` requirement), window-scope targeting, duplicate ids,
  invalid dimensions/rects/radius/formats/color spaces, pixel-area and
  surface-count limits, clipping and corner-radius clamping, visibility,
  z-order, double destroy, navigation and window-close cleanup, CPU frame
  validation (dimensions, format, stride, byte length, overflow, NULL
  buffer), `mark_lost` lossless-once event and rejection of page spoofing of
  `surface.lost`, unavailable-backend reporting/`E_UNSUPPORTED`, missing
  module in minimal/standard profiles, and tooling metadata. **VERIFIED** by
  `ctest` `surface` on macOS 27.0.1.
- **SDK helper tests:** [`surface_tracker.mjs`](../../runtime/tests/surface_tracker.mjs)
  tests viewport clipping, axis-aligned overflow ancestors, horizontal-only
  clipping, fully clipped null results, and `trackSurfaceElement` setRect/hide
  emission and disposal through the real `sdk/api/src/core.ts` source.
- **macOS PAL test:** [`test_pal_cocoa.mm`](../../runtime/tests/test_pal_cocoa.mm)
  checks `tureen_pal_surface_capabilities` reports `available = 0` with
  `public-api-transparency-unavailable` and create returns
  `TUREEN_UNSUPPORTED`; it creates no surface view. The S0a spike evidence is
  in [`experiments/native-surface/RESULTS.md`](../../experiments/native-surface/RESULTS.md).
- **Tooling contract code:** the dev runtime adds `surfaces` and
  `visualMasks` to snapshot results and `incomplete`/`surfaces`/`visualMasks`
  to screenshot results; the CLI and MCP preserve them and evidence bundles
  record `screenshotIncomplete`, `surfaces` and `visualMasks`. `ui.act`
  continues to target DOM placeholders and has no native-input path.
  End-to-end tooling tests with real presented surfaces wait for a platform
  backend; the no-surface behavior remains covered by existing tests.

### Tests still required

- **PAL integration tests (after gates pass):**
  - Linux under Xvfb and a composited Wayland/X11 session: WebKitGTK
    transparent over `GtkGLArea` (or explicit dev CPU backend), corner
    clipping, resize, fullscreen, no-GPU/no-compositor capability reasons;
    existing menus and snapshots unaffected when no surface is used;
    coordinate-space tests with a GTK menu bar present.
  - Windows hosted runner: chosen hosting mode after S0c, DComp swap chain
    below WebView2, input forwarding (mouse, touch, pen, wheel, keyboard,
    IME), drag/drop phases, accessibility, DPI/monitor move, fullscreen,
    menus, close and destroy; compare with existing tests so no regressions
    slip in. Full visual hosting needs maintainer acceptance.
  - macOS only if a separate public-API ADR/spike passes.
- **Negative/security tests:** remote origin and subframe attempts, malformed
  JSON/frame headers beyond the current unit cases, huge allocations, handle
  validation once handle transport exists, producer crash/end, GPU reset
  simulation, close-while-presenting, hide/show, repeated create/destroy leak
  checks under ASan/LSan, fuzz corpora for frame descriptors and surface state
  transitions. The plugin v1 baseline/ABI tests pass unchanged.
- **Tooling tests:** hermetic recording/replay handling of surface operations
  (mocked or marked unsupported), evidence bundle metadata fields, and
  visual-test masking of `visualMasks` rects.

### Benchmarks and observability

No performance claim is made for the first slice because no real backend is
enabled. Add measurement cases to
[BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md) with the first working
platform backend:

- 1080p60 single-layer CPU upload vs shared-memory/zero-copy; 4K60 and
  four-layer 1080p60 with GPU effects (producer plus presentation).
- Frame submit CPU time, dropped frames, p50/p95/p99 frame interval,
  presentation-to-photon latency where measurable, input-to-photon latency
  for a DOM gesture triggering a new frame, memory/VRAM, idle CPU/GPU when
  hidden, and binary size delta by profile.
- Side-by-side with the WebGL2/WebCodecs baseline and with Tauri/Electron
  where comparable, following the methodology rules.

Observability follow-up: dev runtime counters (frames submitted/presented/
dropped, queue depth, backend, last error), inspector surfaces panel, log
records without pixel data, and test/evidence metadata. Release runtimes
expose no dev counters or capture endpoints. The first slice already exposes
`hasFrame` metadata and the `TUREEN_DEV_SURFACE_TEST` dev-only producer.

## 10. Phased plan, gates and remaining questions

### Phase S0 — platform spikes (throwaway prototypes, no public API)

Each spike is recorded as an experiment with raw results under
`experiments/` following the repository experiment rules. The spike does not
need the operation registry or module.

1. **S0a macOS — RUN, GATE FAILED (2026-12-15):** transparent `WKWebView`
   over a `CAMetalLayer` using public APIs only failed on macOS 27.0.1;
   `underPageBackgroundColor` and public layer/window knobs still left an
   opaque white backing. The private `drawsBackground` KVC control proved the
   setup but is rejected. macOS returns `available: false` /
   `public-api-transparency-unavailable` and `E_UNSUPPORTED`; a future
   public-API path needs a separate ADR/spike.
2. **S0b Linux — NOT RUN:** prove `GtkOverlay` with `GtkGLArea` below
   `WebKitWebView`, RGBA visual and `app-paintable`, Wayland and composited
   X11 behavior, X11-no-compositor behavior, no-render-node behavior,
   explicit dev/CI CPU backend (`gpu: false`) if adopted, clipping, input,
   menu-bar coordinate space and `webkit_web_view_get_snapshot` limitation.
   **Gate:** a supported compositor path and honest `available: false` reason
   reporting; no silent software fallback. Until then the PAL reports
   `linux-compositor-spike-pending`.
3. **S0c Windows — NOT RUN:** compare windowed transparency,
   Window-to-Visual hosting (including whether host-controlled visual
   interleaving actually works) and full composition hosting with a
   DirectComposition visual below WebView2; measure impact on mouse,
   touch/pen, IME, drag/drop, focus, accessibility, DPI, menus and existing
   PAL tests. **Gate:** smallest acceptable mode; full visual hosting needs
   maintainer acceptance and regression tests; if no mode avoids unacceptable
   regressions, Windows returns `E_UNSUPPORTED`. Until then the PAL reports
   `windows-hosting-spike-pending`.
4. **S0d data plane — NOT RUN:** agree with the Native Extensions Design on
   CPU frame supply and, if pursued, an OS handle transport; collect
   copy/latency numbers for CPU upload and in-process zero-copy. **Gate:** no
   duplicate sidecar protocol; v1 plugin ABI unchanged; surface becomes an
   adapter.

### Phase S1 — minimum slice (partially implemented; macOS blocked)

Implemented in this slice: `surface` ops and generated SDK/docs; core
manager with permissions/scopes, limits, clipping, geometry updates and
lifecycle cleanup; PAL interface; fake PAL tests; macOS/other PAL unavailable
reporting; trusted in-process CPU sink validation; dev-runtime-only test
producer and `TUREEN_DEV_SURFACE_TEST`; DOM helper in `@tureen/api`; dev
snapshot/screenshot/evidence metadata and masks; `surface.lost` internal loss
path. **No app can supply its own frames until producer integration.**

Not met yet: a production presentation backend (S0a failed on macOS; S0b/S0c
pending Linux/Windows), 1080p60 CPU upload benchmark, `tureen doctor`
capability report, and platform integration tests. Minimal/test-producer
isolation is satisfied: the test producer is linked only into the dev and
preview runtimes, not release profiles.

### Phase S2 — Linux and Windows parity

Implement the S0b/S0c accepted paths with the same opaque PAL contract;
platform capability reporting; platform integration tests in CI; packaging
size and profile measurement. Windows work is explicitly gated on S0c.
**Acceptance:** Linux/Windows integration tests pass on their hosts; Linux
no-GPU/no-compositor reports unavailable or explicit dev CPU backend as
designed; Windows existing window, menu, drop and input tests remain green;
`os.supports`/`surface.getCapabilities` documented difference.

### Phase S3 — producer integration and performance

Adapt the sidecar binary data plane for CPU/shared-memory frames; add
sidecar crash isolation and `surface.lost`; add benchmark cases and a
reference multi-layer producer; evaluate GPU handle import per platform only
after a handle channel exists; keep the control plane unchanged. Coordinate
frame header, backpressure, cancellation and threaded presentation with the
extensions design first. **Gate:** benchmark evidence that native surfaces
meet the motivating goals where WebGL2/WebCodecs do not; sidecar frames are
bounded and crash-safe; ABI v1 test baseline unchanged. **No app frame
source exists before this phase.**

### Phase S4 — optional GPU and future work

Additive plugin ABI v2 drawable handoff after the plugin loader exists; GPU
handle import where a trusted channel is available; mobile evaluation
(iOS `CAMetalLayer` first, after desktop S1/S2 ship and with required host
scaffolding, as a separate future ADR/spike; then Android with its host
gaps); arbitrary transforms/clip paths, per-corner radius, HDR/wide color,
native input routing and multiple textures are separate proposals.

### Out of scope for v1

Mobile, native input routing, surfaces above DOM, multiple WebViews or
per-window multi-document surfaces, arbitrary plugin views or native widget
embedding, games needing custom native pipelines, arbitrary CSS
transforms/clip paths, rounded-corner ancestor clipping in the helper,
video decode/encode/effects in the runtime, HDR/wide-gamut, cross-window
surface moving, OS-handle frame transport in this module, and guaranteed
composited screenshots on every platform.

### Remaining open questions and spikes

The ten review decisions are settled above (product scope; public-API-only
macOS; Windows hosting preference; Linux support policy; producer contract;
naming/tier/permissions; tooling incomplete contract; release profiles; SDK
helper; mobile). The open items are execution spikes, not scope questions:

1. **macOS:** is there a public-API path to transparent WKWebView over a
   sibling layer on any supported macOS version? If yes, open a separate ADR
   and spike; if not, keep macOS `E_UNSUPPORTED`.
2. **Linux S0b:** prove the Wayland/composited X11 path, explicit CPU
   dev/CI backend contract, compositor/RGBA/render-node detection and
   menu-bar coordinate handling before enabling any Linux backend.
3. **Windows S0c:** run the hosting comparison; determine whether
   Window-to-Visual permits host-controlled interleaving; obtain maintainer
   acceptance and regression coverage if full visual hosting is required;
   otherwise keep Windows `E_UNSUPPORTED`.
4. **Producer integration:** agree frame header/backpressure/cancellation
   and shared-memory/CPU frame semantics with the Native Extensions Design;
   decide OS-handle transport ownership and future plugin ABI v2; publish the
   first concrete producer path before making `surface` app-ready.
5. **Release:** publish signed full runtime manifests for supported targets
   and measure the full-profile binary/framework size delta; keep minimal
   untouched and current release tooling honest (Linux minimal+full and macOS
   minimal origin manifests staged unsigned today).
6. **Tooling follow-up:** optional screenshot compositing per platform,
   dev-only frame capture under redaction rules, inspector surfaces panel,
   and end-to-end surface metadata/tooling tests once a backend presents.
7. **SDK helper:** revisit declarative DOM binding only if real apps need it
   beyond `trackSurfaceElement`; keep runtime API rect-based.
8. **Mobile:** separate future ADR/spike for iOS after desktop S1/S2 ship;
   no mobile slice in v1.
