# S0 Native Surface Spikes — Results

Date: 2026-12-15. Evidence labels follow the repository convention
(**VERIFIED**, **UNVERIFIED**).

## S0a macOS public-API transparency gate — FAILED

**VERIFIED** on Apple M1, macOS 27.0.1 (26A434), Apple clang 21.0.0.21000503,
logged-in GUI session with screen-capture access enabled. The run followed
the maintainer's explicit instruction to use this Mac for S0a. Prototype:
[`s0a_macos.mm`](s0a_macos.mm), script: [`run_s0a.sh`](run_s0a.sh).

Setup: a 400x300 window content view has a sibling `NSView` below a
`WKWebView`. The lower view is backed by a `CAMetalLayer` that a Metal clear
pass paints solid green. The page has `html, body { background: transparent }`
and one opaque blue DOM panel at `(200,50,150,150)`. The window is captured
and five pixels are sampled; the shown values are raw bytes from the image
data provider (BGRA on this host).

| Mode | APIs used | Lower-left pixel (outside DOM panel) | DOM panel pixel | Result |
|---|---|---|---|---|
| 0 | Public only: CSS transparent page, `underPageBackgroundColor = clearColor` | `255 255 255 255` (white) | blue (`245 0 0 255` bytes) | WebView draws opaque white over the Metal layer; **fails** |
| 2 | Public only + `webView.wantsLayer`, clear layer background, `layer.opaque = NO` | `255 255 255 255` (white) | blue | **fails** |
| 3 | Public only + non-opaque window, clear window background, layer knobs | `255 255 255 255` (white) | blue | **fails** |
| 1 | Diagnostic control only: private KVC `[web setValue:@NO forKey:@"drawsBackground"]` | green (`76 251 117 255` bytes; colour-profile converted) | blue | Lower layer visible and DOM panel stays above, proving the setup works; the API is private and **rejected** for Tureen |

The page's computed body background is `rgba(0, 0, 0, 0)` in every mode, so
the white is `WKWebView`'s own backing over the sibling layer, not CSS. The
WebKit header documents `underPageBackgroundColor` as the colour behind the
active page for areas such as scroll bouncing, not as a page-transparency
switch (**VERIFIED (doc)**,
[`WKWebView.h`](https://developer.apple.com/documentation/webkit/wkwebview/underpagebackgroundcolor)).
No public `WKWebView` transparency property exists in the macOS 27 SDK
headers inspected.

**Gate decision (settled decision 2):** public-API WKWebView transparency
over a sibling `CAMetalLayer` is not available on macOS as tested. macOS
native surface presentation returns `E_UNSUPPORTED` (capabilities
`available: false`, reason `public-api-transparency-unavailable`). No private
KVC is used by the runtime. ADR 0017 remains **Proposed**; macOS can be
revisited with a separate ADR if a public API path appears. WebGL2 +
WebCodecs remains the macOS baseline.

### Limits of the evidence

- One OS/hardware combination (macOS 27.0.1 on Apple M1) was tested. Older
  macOS versions and Intel Macs are **UNVERIFIED**; the SDK headers and
  `underPageBackgroundColor` documentation give no public switch there.
- Capture used the obsolete `CGWindowListCreateImage` symbol via `dlsym` as a
  throwaway oracle (it includes the title bar and shadow). Renderer
  transparency is inferred from the sampled content pixels and the private
  control; no runtime screenshot code uses that symbol.
- DOM input hit-testing, fullscreen, DPI changes and 1080p60 presentation
  were not run because the transparency gate failed first.

## S0b Linux — NOT RUN

Needs a Linux host with a composited Wayland or X11 session, WebKitGTK and a
DRM render node (or an explicit CPU/dev backend) to test `GtkOverlay` /
`GtkGLArea` below `WebKitWebView`, RGBA visual, `app-paintable` and
`webkit_web_view_get_snapshot`. The runtime currently reports capabilities
unavailable with reason `linux-compositor-spike-pending` and creates no
surface.

## S0c Windows — NOT RUN

Needs a Windows host with WebView2 to compare windowed transparent,
Window-to-Visual (including whether host-controlled visual interleaving is
possible) and full composition hosting. The runtime currently reports
capabilities unavailable with reason `windows-hosting-spike-pending` and
creates no surface.

## S0d data plane — NOT RUN

Frame-header/backpressure/cancellation semantics are designed with the
Native Extensions Design; the first slice only has the trusted in-process CPU
sink and a dev-only test producer. No sidecar frames or OS handles are
transferred.
