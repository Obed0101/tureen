# API Design

Status: **Draft**. Defines how Tureen's public APIs are shaped, named,
versioned and generated. Module contents are listed to scope the work; exact
signatures are finalized per module in Phase 6.

## Principles

1. **Typed and async.** Every native call returns a `Promise` or a stream and
   accepts `{ signal, timeoutMs }`.
2. **Modular imports.** `import { readTextFile } from "@tureen/api/fs"`. Tree
   shaking removes unused JS; the manifest removes unused native code.
3. **Capability-aware.** Every operation declares the permission it needs. A
   missing permission is an `E_PERMISSION_DENIED` error, never a silent no-op.
4. **Explicit platform differences.** `platform.supports("tray.menu")` style
   capability queries instead of guessing from `navigator.userAgent`.
5. **Familiar shapes.** Where Tauri's v2 JS API has a good shape, Tureen keeps a
   similar name to ease migration (see
   [FEATURE_PARITY](../product/FEATURE_PARITY.md)).
6. **One definition.** Native validators, TS types, CLI and MCP schemas and docs
   are generated from operation definitions.

## Operation definitions

Each operation is defined once:

```jsonc
{
  "op": "fs.readFile",
  "summary": "Read a file as bytes.",
  "params": { "path": { "type": "string", "format": "tureen-path" } },
  "result": { "type": "bytes" },
  "permission": "fs:read",
  "scope": { "kind": "path", "from": "params.path" },
  "platforms": ["macos", "windows", "linux", "ios", "android"],
  "streaming": false,
  "since": "0.1.0",
  "stability": "experimental"
}
```

Generators emit:

- native dispatch table and argument validators,
- `@tureen/api` TypeScript functions and types,
- reference documentation and `llms.txt` sections,
- for dev operations: CLI subcommands, `--json` schemas and MCP tool schemas.

The definition format is a JSON Schema subset in `runtime/ops/<module>.json`
([ADR 0008](../decisions/0008-operation-definitions.md)). Phase 3 generates the
native tables, the TypeScript functions in [`sdk/api`](../../sdk/api/README.md)
and the [reference docs](../../docs/reference/README.md); CI fails when the
committed output drifts from the definitions. `llms.txt` sections and CLI or
MCP schemas for dev operations are **not implemented** yet (Phase 4).

Third-party sidecar operations use the same definition format and generator
([ADR 0017](../decisions/0017-sidecar-first-native-extensions.md),
[PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#shared-operation-model)). Plugin definitions
add top-level `type: "stream"` properties, optional `streamChunkBytes`,
`streamWindow` and `timeoutMs` fields, and an optional path-scope
`acceptsUserGrants` list for existing `fs` user grants; core definitions are
unchanged. The runtime loads plugin operations from a verified canonical
registry, applies the same policy and validation path, and never registers
operations from a sidecar message. Plugin packages generate their own TS
bindings and docs instead of editing the committed core generated files.

## Naming

| Item | Convention | Example |
|---|---|---|
| Module | lowercase noun | `fs`, `dialog`, `window` |
| Operation | `module.verbNoun` | `fs.readTextFile`, `window.setTitle` |
| Event | `module:event-name` | `window:focus-changed` |
| Permission | `module:action` | `fs:read`, `shell:spawn` |
| Error code | `E_UPPER_SNAKE` | `E_NOT_FOUND` |
| Config keys | camelCase | `app.windows[0].minWidth` |

## Asset protocol

Local files are served on the app scheme:
`tureen://app/__tureen/file?path=<percent-encoded absolute path>`. Windows
serves the app from `https://tureen.localhost`, so the URL there is
`https://tureen.localhost/__tureen/file?path=...`; the runtime maps it to the
same route.

- `GET` and `HEAD` only. `HEAD` returns the same headers without a body.
- Authorization is the calling window's `fs:read` scope, checked for the
  requested path and again for the resolved path. Directories, non-regular
  files and symlinks whose target is outside the scope are refused. The route
  never falls through to packed assets.
- `Range: bytes=start-end`, `bytes=start-` and `bytes=-suffix` return `206`
  with `Content-Range`, `Content-Length` and `Accept-Ranges: bytes`. An
  unsatisfiable range returns `416` with `Content-Range: bytes */<size>`.
  Malformed, multiple and missing ranges are served as a rangeless `200`
  with the full `Content-Length` and `Accept-Ranges: bytes` (WebKitGTK's
  media loader starts without `Range`). Responses above 16 MiB are not
  capped; `Content-Range` and `Content-Length` describe the full response,
  and the dev listener and streaming scheme paths serve the body from the
  file in bounded chunks.
- The MIME type comes from the file extension; unknown types are
  `application/octet-stream`.
- `assetUrl(path)` in `@tureen/api` formats the URL for the current app
  origin. It does not authorize; the scheme handler does.
- The default CSP keeps `media-src 'self' blob:` and
  `img-src 'self' data: blob:`, which cover the route. An app that replaces
  the CSP must keep `'self'` for those directives.
- In development the page is at `http://127.0.0.1:<port>`. On macOS 27 the
  WKWebView loads `tureen://` images, `<video>` and `<audio>` subresources
  from that origin, and the media loader sends `Range` from the first request
  (**VERIFIED** in
  [test_pal_cocoa](../../runtime/tests/test_pal_cocoa.mm)). GTK and WebView2
  are **UNVERIFIED**. Production pages are on the app origin, where the
  media loader sends Range requests.
- When `tureen dev` sets `TUREEN_DEV_URL`, `tureen-dev-runtime` also starts
  a fallback listener bound to `127.0.0.1:0` for engines that block the
  subresource:
  `http://127.0.0.1:<port>/<session-token>/__tureen/file?path=<encoded absolute path>`.
  The token is 128 random bits per dev session and is part of the path. The
  runtime injects it, with the listener origin, as
  `window.__TUREEN_DEV_ASSET_ORIGIN` and `window.__TUREEN_DEV_ASSET_TOKEN`;
  `assetUrl(path)` uses the loopback URL when both are present and the app
  URL otherwise. The listener serves `GET` and `HEAD` with the same
  `fs:read`, symlink, MIME, Range and streaming rules as the scheme route, adds
  `Access-Control-Allow-Origin` for the configured dev origin and
  `Cross-Origin-Resource-Policy: cross-origin`, and returns 403 for a wrong
  or missing token. It exists only in `tureen-dev-runtime`: the release
  runtime, `tureen build` output and the CLI open no listener.

## Errors

```ts
class TureenError extends Error {
  readonly code: TureenErrorCode;   // stable, documented
  readonly op?: string;             // operation that failed
  readonly details?: unknown;       // structured, never secrets
}
```

Registry (initial): `E_PERMISSION_DENIED`, `E_INVALID_ARGUMENT`,
`E_NOT_FOUND`, `E_ALREADY_EXISTS`, `E_UNSUPPORTED`, `E_CANCELLED`, `E_TIMEOUT`,
`E_LIMIT`, `E_IO`, `E_NETWORK`, `E_BUSY`, `E_INTERNAL`. New codes are additive;
Phase 6 added `E_SIGNATURE` (an update failed signature or hash checks).
[ADR 0017](../decisions/0017-sidecar-first-native-extensions.md) proposes two
more additive codes for the sidecar host (not implemented): `E_PROTOCOL`
(malformed sidecar frame/control message, handshake/version/ops mismatch or
invalid result/event) and `E_PLUGIN_CRASHED` (a sidecar exited or crashed while
a call or stream was in flight).

## Module catalog

Tier legend: **core** = in every runtime; **std** = in the `standard` profile;
**opt** = optional module; **dev** = dev runtime only.

| Module | Tier | Scope (first version) | Notes |
|---|---|---|---|
| `app` | core | info, exit, restart, lifecycle events, single instance | |
| `window` | core | create/close, multi-window, size/position, show/hide, decorations, transparency, fullscreen, focus, events | multi-webview later |
| `event` | core | emit/listen across windows and native | |
| `path` | core | app data/config/cache/log dirs, home, temp, resource and executable dirs | no filesystem access by itself |
| `os` | core | platform, arch, version, locale, `supports()` | |
| `fs` | std | read/write text and bytes, stat, readDir, mkdir, remove, rename, watch, streams | path scopes mandatory |
| `dialog` | std | open/save file, message, confirm, list/revoke grants | picks are session grants; a save pick grants read and write; `persist` makes them durable |
| `clipboard` | std | text, image, HTML | |
| `shell` | std | `open` URL/path with default handler, `reveal` in the file manager | spawn lives in `process` |
| `notification` | std | show, permission state | |
| `menu` | std | app and context menus | |
| `tray` | opt | tray icon and menu | platform-dependent |
| `shortcut` | opt | global shortcuts | Wayland limitations documented |
| `process` | opt | spawn allowlisted commands, sidecars, stdio streams, kill, env | strict scopes |
| `http` | opt | native fetch bypassing CORS for allowlisted URLs, streaming | |
| `websocket` | opt | native client for allowlisted URLs | |
| `store` | opt | persistent key-value store | |
| `sql` | opt | SQLite | adds SQLite to the binary |
| `deeplink` | opt | register and receive URL schemes | install-time registration differs per OS |
| `dragdrop` | std | drag phases and file drop events with paths gated by scopes; optional session or persisted grants | core until Phase 6; it needs a window and the `fs` scope |
| `updater` | opt | check, download, verify signature, install | |
| `log` | opt | structured logs to file and console | |
| `devbridge` | dev | inspection and automation | never in release |

Anything not in this list is a plugin until demand proves otherwise.

Phase 6 status: `fs`, `dialog`, `clipboard`, `shell`, `notification`,
`menu`, `dragdrop`, `tray`, `process`, `http`, `store`, `deeplink`,
`updater` and `log` are implemented with the signatures in
[`runtime/ops`](../../runtime/ops/) and the
[generated reference](../../docs/reference/README.md). On Linux all of them
work (**VERIFIED**, [results](../../runtime/RESULTS.md#phase-6)). On macOS
and Windows `dialog`, `clipboard`, `shell`, `notification`, `menu`,
`dragdrop`, `tray` and `http` also work (**VERIFIED** on hosted runners,
[macOS](../../runtime/RESULTS.md#macos),
[Windows](../../runtime/RESULTS.md#windows-native-hosted-runner)).
`updater` uses the same slots, trial start and rollback on all three
systems; on Windows and macOS its tests pass on hosted runners
(**VERIFIED** on hosted runners,
[results](../../runtime/RESULTS.md#updater-on-windows-and-macos)). `fs`, `store`, `log`, `deeplink`, `dialog.listGrants` and
`dialog.revokeGrant` are portable code; `process` is POSIX code that runs
in the macOS unit tests and is **not implemented** on Windows. `shortcut`, `websocket` and `sql`
are **not implemented**. Not implemented in the first version: `fs`
streams (whole files only), streaming in `http`, single-instance
forwarding of deep links outside Linux, and registering deep-link schemes
with the OS at install time.

Profiles: the release runtime (`tureen-runtime`) is built with the
`minimal` profile (core modules only) unless CMake sets
`TUREEN_RUNTIME_PROFILE` to `standard` (core and std) or `full` (all
modules). Sample apps and the dev runtime use `full`
([ADR 0010](../decisions/0010-module-settings-and-session-grants.md)).

### Persistent grants (P4a)

[ADR 0013](../decisions/0013-persistent-file-grants.md) makes a user pick
survive a restart. `dialog.open` and `dialog.save` accept `persist: true`
(default `false`), and `dragdrop.enable` accepts
`grant: "none" | "session" | "persistent"` (default `"none"` when omitted on
the first enable; a later enable without `grant` keeps the mode already set,
so a client that re-enables on every subscription does not reset it). A save
pick grants both `fs:write` and `fs:read`: the app must be able to read back the
file the user chose. An open pick grants `fs:read`. A repeated pick reuses an
existing grant for the same path and kind instead of adding a duplicate. A
drop with a grant mode resolves each path, checks `fs:read`, and adds the
grant before `dragdrop.drop` names the path. A path denied by a deny rule, a
missing `fs:read` permission, a reserved path or an invalid path stays
withheld and is never granted.

Persisted grants live in `$APPDATA/.tureen/grants.json` (directory `0700`,
file `0600`, written atomically). The file is app-global, not
project-global: a project reopened on another machine or account re-picks
its media. It is keyed by app id and manifest window label:

```json
{
  "version": 1,
  "app": "com.example.editor",
  "windows": {
    "main": [
      { "id": 7, "path": "/Volumes/Media/clip.mp4", "access": "fs:read",
        "recursive": false, "addedAt": 1765500000000 }
    ]
  }
}
```

Entries carry a stable id, the canonical path, `access` (`fs:read` or
`fs:write`; `dialog.listGrants` reports these as `read` and `write`), the
recursive flag and the epoch milliseconds. A save pick therefore has two
entries for one path, one read and one write. The store is capped at 1024
entries and 1 MiB; a malformed, oversized, duplicate or unknown-shape file
is ignored with a log line and never trusted. `$APPDATA/.tureen` is a
registered private path, so `fs`, the asset route and process path arguments
deny it with `reserved-path` even when the page's scope allows `$APPDATA/**`.

Persisted entries are applied only to a window created from
`tureen.json` `windows[]` with the same label, never to `window.create`.
They become session-style capabilities: they add allow rules only, so a
window that no longer has `fs:read` or `fs:write` cannot use them, and deny
rules still win. A dynamic window, or an unavailable store, falls back to a
session grant and the runtime logs it. Symlinks are resolved again on every
use, so a target swapped after the pick does not match. `dialog.listGrants`
returns session and persisted grants with `persisted` and `addedAt`;
`dialog.revokeGrant` deletes the persisted entry and rebuilds the policy
immediately.

**VERIFIED** by [`test_modules`](../../runtime/tests/test_modules.cpp)
(restart, list and revoke, capability and label binding, symlink swap, deny
wins, file guards, private path, drop grants) and
[`test_runtime`](../../runtime/tests/test_runtime.cpp) (file parser).
Windows file modes and the real platform pickers in this phase are
**UNVERIFIED**; the file code is shared and covered by the macOS POSIX
tests.

### Cancellable close (P4b)

[ADR 0016](../decisions/0016-cancellable-window-close.md) lets a page ask
before its window closes. The guard is off by default.
`window.setCloseGuard({ enabled })` turns it on for one window
(`window:close`, window scope; the target defaults to the calling window).
Enabling it twice does nothing. Disabling it also clears a pending request.

With the guard on, the native close button, `window.close` without
`force`, Cmd+W and an app quit emit `window.close-requested` to that window
with an empty payload and keep it open:

```ts
import { window as win } from "@tureen/api";

await win.setCloseGuard({ enabled: true });
const off = win.onCloseRequested(() => {
  void win.cancelClose();  // or: void win.close({ force: true });
});
```

The page answers with `window.close({ force: true })`, which closes the
window immediately, or `window.cancelClose()`, which clears the pending
request and keeps it open. A second request while one is pending is
coalesced: no second event and no timer. A page that never answers holds
the window open; the operating system's force-quit still works. The guard
belongs to the window, not the document: it survives a page reload until
the page disables it, so the reloaded page must register a handler again or
disable the guard. A reload drops an unanswered request and cancels a quit
that was waiting on it; the next close asks again. A force close clears the
pending state and does not ask again.

An app quit asks every guarded window. If any window is guarded, the quit
is cancelled and no window is destroyed; a later forced close of the last
guarded window resumes the quit with its original exit code, while
`window.cancelClose()` cancels it. Quitting with no guarded window proceeds
immediately. On macOS the platform terminate path (Cmd+Q,
`applicationShouldTerminate:`) asks the same gate through the PAL
`on_quit_request` callback, so the PAL never stops the loop first.

**VERIFIED** by [`test_modules`](../../runtime/tests/test_modules.cpp)
(permissions and scope, force and default close, coalescing, cancel,
disable, no timeout, in-flight work, quit veto/allow and resume) and
[`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) (Cmd+W, native
close button, forced close and terminate veto). GTK `delete-event` and
Windows `WM_CLOSE` are **UNVERIFIED** in this phase.

### Window chrome and state (P5a)

`tureen.json` `windows[]` and `window.create` accept the same chrome fields,
with the same validation and defaults:

| Field | Values | Default |
|---|---|---|
| `minWidth`, `minHeight` | integers 0–16384; content minimum | `0` (no minimum) |
| `center` | boolean | `true` (Tureen; Tauri uses `false`) |
| `backgroundColor` | `#RRGGBB` or `#RRGGBBAA` | platform background |
| `titleBarStyle` | `visible`, `hidden`, `overlay` | `visible` |
| `hiddenTitle` | boolean | `false` |
| `theme` | `system`, `light`, `dark` | `system` |
| `state` | boolean; persist geometry by label | `false` |
| `preventOverflow` | boolean; keep a titlebar strip reachable | `true` |
| `trafficLightPosition` | object `{ "x": 0–1024, "y": 0–1024 }`; macOS traffic-light inset | unset |

macOS maps `hidden` and `overlay` to
`NSWindowStyleMaskFullSizeContentView`, `titlebarAppearsTransparent` and
`titleVisibility = Hidden`, so the page draws under the title bar while the
traffic lights stay. `trafficLightPosition` moves the three standard window
buttons: the title-bar container grows to `close.height + y`, with its top
edge on the window top, and each button moves to `x + i * spacing`, as in
tao's `inset_traffic_lights`. The buttons keep their native y in the taller
container, so their visible offset from the window top grows with y — the
position Tauri shows for the same value. The PAL captures the native geometry
before the first inset and re-applies it after a title change, a resize and
leaving native fullscreen, where AppKit resets the frames; GTK, Windows and
mobile ignore the field (mobile returns `E_UNSUPPORTED` for it like the other
desktop chrome). The window `backgroundColor` and the WebView
`underPageBackgroundColor` use the parsed color, `contentMinSize` carries
the minimum, `theme` sets the window `NSAppearance`, and `center` or the
restored position is applied before the first show. `preventOverflow`
keeps at least 80 by 28 points of the titlebar reachable on move, resize,
restore and `setPosition`; it only moves a window whose titlebar is no
longer reachable, so a window that is as large as the visible screen does not
snap back to the visible origin.

`window.getInfo` and `window.list` report `fullscreen`, populated from
`tureen_pal_window_get_fullscreen`; Windows has no query and reports
`false`.

`state: true` stores `x`, `y`, `width`, `height` and `maximized` per label
in `$APPDATA/window-state.json`:

```json
{
  "version": 1,
  "windows": {
    "main": { "x": 120, "y": 80, "width": 1200, "height": 800,
              "maximized": false, "visible": true,
              "fullscreen": false, "decorations": true }
  }
}
```

The file is loaded before the first window and applied before the first
show. Dimensions are content sizes in logical pixels; `x` and `y` are the
frame's top-left in a virtual screen space whose origin is the primary
screen's top-left and whose y grows downward (the Cocoa PAL converts).
`visible`, `fullscreen` and `decorations` are written when the platform can
report them (Windows has no fullscreen query and omits the field). The
restore applies geometry and `maximized`; the other three are informational:
the manifest's `visible` still decides whether a window opens hidden. A
malformed file or entry is ignored with a log line; a saved rectangle is
clamped to the visible work area of the nearest screen, and an unusable
entry leaves `center` in charge. Saving is debounced (`500 ms`) on move and
resize, and runs immediately on close and quit. A maximized window saves
its last normal geometry, so the next restore is not the zoomed frame.

The file sits directly in `$APPDATA`, not in the private `.tureen`
directory: a page with `fs:write` on `$APPDATA/**` may edit it. Every field
is validated and the geometry is clamped again, because window geometry is
not a security boundary.

PAL additions used by the core:
`tureen_pal_window_get_position`, `tureen_pal_window_set_position`,
`tureen_pal_window_set_maximized`, `tureen_pal_window_get_maximized`,
`tureen_pal_window_get_fullscreen`, `tureen_pal_window_get_decorations`,
`tureen_pal_screen_work_area`, and the `on_window_geometry` callback.

Platforms:

- macOS: all chrome fields and state getters/setters are **VERIFIED** by
  [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) (style mask,
  transparency, title visibility, content minimum, background, appearance,
  centering, position round trip, maximize, fullscreen, decorations,
  prevent-overflow, traffic-light inset, and the inset re-applied after a
  title change and a fullscreen exit).
- GTK: minimum size, background, centering, position and maximize map to
  GTK calls; `theme` is approximated with the global
  `gtk-application-prefer-dark-theme`; `hidden`/`overlay` title bars and
  `hiddenTitle` return `E_UNSUPPORTED`; prevent-overflow applies at
  placement, not during a user drag. **UNVERIFIED** in this phase.
- Windows: minimum size (`WM_GETMINMAXINFO`), background
  (`ICoreWebView2Controller2::put_DefaultBackgroundColor`), centering,
  position and maximize map to Win32/WebView2 calls; `hidden`/`overlay`
  title bars, `hiddenTitle` and non-system themes return `E_UNSUPPORTED`;
  fullscreen is not reported; prevent-overflow is clamped with the system
  DPI. **UNVERIFIED** in this phase.
- Android and iOS return `E_UNSUPPORTED` for position, maximize and chrome.

**VERIFIED** for the state file, restore, clamp, center interaction,
multi-monitor, maximized, damaged/oversized input, debounce, close and quit
by [`test_modules`](../../runtime/tests/test_modules.cpp) against the fake
PAL.

### Window dragging (P5b)

`window.setMaximized` (`maximized`, boolean) and `window.toggleMaximize`
(`window:modify`, window scope, target defaults to the calling window) set or
toggle the native zoom/maximize state, which is the resize-maximize state, not
fullscreen. `window.getInfo` and `window.list` report it as `maximized`. The
Tauri shim maps `Window.maximize()`, `unmaximize()`, `toggleMaximize()` and
`isMaximized()` to these operations. The page bridge treats a double click on
an empty drag region as `window.toggleMaximize` on mouseup (macOS behavior), so
a double click that becomes a drag does not toggle; interactive controls keep
their own double-click behavior.

`window.startDragging` (`window:modify`, window scope, target defaults to the
calling window) starts a native window move from the page. Call it from a
`mousedown` handler: the gesture uses the current mouse-down, and the pointer
does not need to be on the native title bar. The page bridge binds
`[data-tauri-drag-region]` on the primary button to it; buttons and
interactive controls inside the region keep their behavior. The Tauri shim
maps `Window.startDragging()` to the operation.

Platform behavior:

- macOS uses `performWindowDragWithEvent:`. If `NSApp.currentEvent` is
  already a mouse-down it is used directly; otherwise, while a mouse button
  is still held, the PAL synthesizes a mouse-down at the current pointer
  (tao does the same) because the asynchronous call can arrive after the
  event queue moved on. With no held button it returns `E_UNSUPPORTED`. A
  zoomed (maximized) window is
  unzoomed before the drag, so the gesture restores its normal size and
  moves that frame, like a native title-bar drag. `performWindowDragWithEvent:`
  returns immediately and may never deliver a mouseUp, so the PAL keeps the
  drag state and polls `NSEvent.pressedMouseButtons` on a short timer until
  the button is released. While the window server moves the window,
  `windowDidMove:` does not apply
  `preventOverflow`: changing the frame during the drag ends it and snaps
  the window back to the zoomed frame. A zoomed window is skipped as well.
  The PAL only checks titlebar reachability when the gesture ends, so a
  window that is as large as the screen keeps the position the drag gave it.
  WKWebView does not report
  support for `-webkit-app-region` in the tested build (**VERIFIED**:
  `CSS.supports('-webkit-app-region', 'drag')` is false), so the bridge
  binding, not the CSS property, is the supported path. The
  outside-a-mouse-down error and the zoomed-drag state are **VERIFIED** by
  [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm); the actual drag
  gesture is **UNVERIFIED** because the native test cannot synthesize a
  trusted mouse-down without driving the GUI.
- GTK calls `gtk_window_begin_move_drag` with button 1 and the pointer
  position when GDK reports the primary button held, and returns
  `E_UNSUPPORTED` otherwise. The page message arrives outside a GDK event,
  so the timestamp comes from `gtk_get_current_event_time()` and is often 0;
  Wayland compositors may ignore the request. **UNVERIFIED**.
- Windows calls `ReleaseCapture` and sends `WM_NCLBUTTONDOWN` with
  `HTCAPTION` while the primary button is held, and returns `E_UNSUPPORTED`
  otherwise. **UNVERIFIED**.
- Android and iOS return `E_UNSUPPORTED`.

### Menus (P6a)

`menu.setWindowMenu` stores the parsed menu tree per window after it reaches
the PAL. The stored tree keeps each item's `id`, label, enabled and checked
state, accelerator, role and submenu items, and it is cleared when the window
closes. `menu.setItem` and `menu.setSubmenuItems` change the stored tree,
rebuild the window menu through the PAL and keep every other item. A rebuild
that the PAL rejects leaves the stored tree unchanged.

**Roles.** A menu item may carry `role` instead of an id:

| Role | AppKit action (target) |
| --- | --- |
| `about` | `orderFrontStandardAboutPanel:` (`NSApp`) |
| `services` | the application Services menu |
| `hide` | `hide:` (`NSApp`) |
| `hideOthers` | `hideOtherApplications:` (`NSApp`) |
| `showAll` | `unhideAllApplications:` (`NSApp`) |
| `quit` | `terminate:` (`NSApp`), through the P4b quit gate |
| `close` | `performClose:` (first responder), through the P4b close gate |
| `minimize` | `performMiniaturize:` (first responder) |
| `zoom` | `performZoom:` (first responder) |
| `fullscreen` | `toggleFullScreen:` (first responder) |
| `undo`, `redo` | `undo:`, `redo:` (first responder) |
| `cut`, `copy`, `paste`, `selectAll` | the matching editing selector (first responder) |

A role item has no id, cannot be a check item, cannot carry an accelerator or
submenu items, and never emits `menu.click`. `app` is the exception: it is
only valid at the top level of a window menu, at most once. Its items are
merged with the standard About, Services, hide/show, Close and Quit items, so
the runtime never prepends a second application menu. A caller-provided role
replaces the matching standard item instead of duplicating it.

GTK maps `about`, `quit`, `close`, `minimize`, `zoom`, `fullscreen`,
`undo`, `redo`, `cut`, `copy`, `paste` and `selectAll` to the matching GTK or
WebKitGTK action; `services`, `hide`, `hideOthers` and `showAll` have no GTK
equivalent and appear disabled. Windows maps `quit`, `close`, `minimize` and
`zoom`; the other roles appear disabled. On both platforms a role with no
direct action is shown with its label and never runs a different command.
Tray menus accept the same roles; macOS maps them, while GTK and Windows
tray menus show the label without an action (a documented gap).

**Mutation.** `menu.setItem({ id, label?, enabled?, checked?, accelerator? })`
(`menu:set`) changes one item by id and returns `E_NOT_FOUND` for an unknown
id. A role item and a submenu parent are rejected, and `checked` only applies
to an item created as a check item. An empty accelerator removes the shortcut.

`menu.setSubmenuItems({ id, items })` (`menu:set`) replaces the items of one
submenu, which is the Open Recent path. It applies the same caps as
`menu.setWindowMenu` (4 levels, 512 items in the tree, unique ids) and allows
an empty array, so removing the last entry keeps an empty submenu instead of
turning it into a clickable leaf.

Custom items still emit `menu.click` through their id. The Tauri shim maps
`About`, `Services`, `Hide`, `HideOthers`, `ShowAll`, `Quit`, `CloseWindow`,
`Minimize`, `Maximize`, `Fullscreen`, `Undo`, `Redo`, `Cut`, `Copy`, `Paste`,
`SelectAll` and `Separator` to roles instead of page-side actions.
`Menu.setAsAppMenu` sends one top-level `app` role item, item setters call
`menu.setItem`, and a role or submenu property change re-sets the menu.
`Container` mutations call `menu.setSubmenuItems` (or re-set the menu at the
top level). The Rust `on_menu_event`/menu-action bridge
of a Tauri app is a port-side change; the shim dispatches `menu.click` by id
to the item `action` callbacks.

**VERIFIED** by [`test_modules`](../../runtime/tests/test_modules.cpp)
(role trees, mutation of each field, unknown id, role and parent rejection,
Open Recent replacement, caps, app role) and
[`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) (role selectors and
key equivalents, copy and paste in a text field, dynamic label/enabled/
checked, Open Recent, merged application menu, Close/Quit gate selectors).
GTK and Windows role dispatch and the merged application menu are
**UNVERIFIED** beyond cross-compilation.

### Drag events, accent, open/reveal and Tauri detection (P6b)

**Drag phases.** While drops are enabled, a file drag over a window emits
`dragdrop.enter`, zero or more `dragdrop.over`, and then either
`dragdrop.drop` or `dragdrop.leave`. Every payload has `paths` and,
where the platform reports it, `position` as `{ "x": <int>, "y": <int> }`
in physical pixels from the top-left corner of the page area; `drop` also
has the P4a `denied` count. The phases require `dragdrop:receive`; a
revoked permission or `dragdrop.disable` stops them immediately.

`paths` holds the canonical paths inside the window's `fs:read` scope.
Enter, over and leave never add a grant; only a drop is user consent, and
the P4a rule still applies: with `grant: "session"` or `"persistent"` the
drop resolves each path, adds the grant, and then checks `fs:read` again
before naming it. Deny rules, reserved paths and invalid paths stay
withheld and are never granted. Leave always sends an empty list.

Platform behavior:

- macOS uses the WebView's `NSDraggingDestination` methods
  (`draggingEntered:`, `draggingUpdated:`, `draggingExited:`) and converts
  `draggingLocation` to top-left backing pixels. **VERIFIED** by
  [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm).
- GTK has no enter signal: the first `drag-motion` is the enter, later
  motions are over, and `drag-leave` is leave. GDK hides file names until
  the drop, so the phases carry `paths: []`; the position is the widget
  coordinate times the scale factor. **UNVERIFIED** in this phase.
- Windows uses the WebView2 DOM events (`dragenter`, `dragover`,
  `dragleave`) posted to the host through the existing web-message
  channel, not a native `IDropTarget`. The DOM hides file names until the
  drop, so the phases carry `paths: []`; the position is
  `clientX`/`clientY` times `devicePixelRatio`. The host accepts the
  message only from the app origin, as it does for drops. **UNVERIFIED**.
- Android and iOS return `E_UNSUPPORTED`.

The Tauri shim's `Window.onDragDropEvent` enables drops, subscribes to the
four events and sends Tauri's `{ type, paths, position }` payload; a
platform without a position sends `0,0`.

**System accent.** `os.accentColor` (`os:read`) returns
`{ "accent": "#RRGGBB" | null }`. macOS converts
`NSColor.controlAccentColor` to sRGB (**VERIFIED** by
[`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm)). Windows reads
the current DWM accent value, which `UISettings` mirrors; the MinGW build
has no C++/WinRT (**UNVERIFIED** at runtime). Linux returns `null`: GTK3
and WebKitGTK expose no theme-independent accent and the runtime does not
link libadwaita (**UNVERIFIED** on Linux in this phase; the platform
function returns `TUREEN_UNSUPPORTED`). Mobile returns `E_UNSUPPORTED`.

**Open and reveal.** `shell.open` takes exactly one of `url` or `path`.
A URL must still match the `shell` scope. A path must be absolute, exist,
resolve to a regular file or a folder, and pass `fs:read`; the runtime
opens the canonical path. `shell.reveal({ path })` shows that path in the
file manager under the same checks. Programs, application bundles and
executable files are refused, and neither operation passes a path through
a shell.

- macOS uses `NSWorkspace openURL:` for the document or folder and
  `activateFileViewerSelectingURLs:` for reveal. **VERIFIED** by
  [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) for an
  existing folder, an existing file and the refusals.
- Linux uses `g_app_info_launch_default_for_uri` and
  `org.freedesktop.FileManager1.ShowItems`, falling back to opening the
  containing folder when no file manager implements the interface.
  Executable-bit files and `.desktop` entries are refused.
  **UNVERIFIED** in this phase.
- Windows uses `ShellExecuteExW` and
  `SHOpenFolderAndSelectItems`; executable file types are refused.
  **UNVERIFIED** in this phase.
- Android and iOS return `E_UNSUPPORTED`.

**Tauri detection.** The injected page bridge defines a minimal
`window.__TAURI_INTERNALS__` when it is absent:

- `metadata.currentWindow.label` and `metadata.currentWebview.label` carry
  the runtime window label, injected per window.
- `transformCallback`, `callbacks` and `unregisterCallback` store page
  callbacks; Tureen events still arrive through `__tureen`/`listen`.
- `invoke` rejects every Tauri command with `E_UNSUPPORTED` and a message
  that names the shim. Tureen does not pretend that an app's Tauri
  commands exist; the shim's `invoke` is the supported route.

The bridge never defines `window.__TAURI__`. A Tauri app or library that
tests `__TAURI_INTERNALS__` detects a Tureen host, and one that calls the
internals directly gets a clear error instead of a `TypeError`. The
shim's `isTauri()` returns true through `__tureen`. **VERIFIED** by
[`bridge_tauri.mjs`](../../runtime/tests/bridge_tauri.mjs) (shape,
metadata, callbacks, invoke rejection, no `__TAURI__`).

## Configuration

A single `tureen.json` (JSONC accepted) validated by a published JSON Schema,
readable by the native CLI without Node:

```jsonc
{
  "$schema": "https://tureen.dev/schema/0.1/tureen.json",
  "app": { "id": "com.example.notes", "name": "Notes", "version": "1.0.0" },
  "frontend": { "dist": "dist", "devUrl": "http://localhost:5173", "devCommand": "npm run dev", "buildCommand": "npm run build" },
  "windows": [{ "label": "main", "title": "Notes", "width": 1000, "height": 700 }],
  "capabilities": [
    { "id": "main-files", "windows": ["main"], "permissions": ["fs:read", "fs:write", "dialog:open"],
      "scopes": { "fs": { "allow": ["$APPDATA/**", "$DOCUMENT/Notes/**"] } } }
  ],
  "security": { "csp": "default-src 'self'; img-src 'self' data:" },
  "bundle": {
    "externalBin": ["bin/ffmpeg", "bin/ffprobe"],
    "resources": ["assets", "licenses/third-party.txt"],
    "icon": "icons/icon.icns",
    "copyright": "Copyright 2026 Example",
    "macos": { "minimumSystemVersion": "13.0", "category": "public.app-category.video" }
  }
}
```

Rules: unknown keys are errors; every key is documented in the schema;
`tureen doctor` explains every validation error with a fix.

Phase 3 status: the runtime and `tureen permissions` parse `app`, `windows`,
`capabilities` and `security.csp` with these rules
([`manifest.cpp`](../../runtime/src/core/manifest.cpp)); errors name the key,
for example `windows[0].label: duplicate "main"`. `plugins` must be an object;
plugin discovery and loading are **not implemented**. [ADR 0017](../decisions/0017-sidecar-first-native-extensions.md)
defines the sidecar-first shape: an object map from plugin name to
`{ "path": "<project-relative package dir>", "start": "lazy" | "eager" }`
with no other keys, where `start` defaults to `lazy`. The package's
`tureen-plugin.json` and its `ops/<name>.json` file declare operations,
permissions and targets; `tureen.lock` version 2 pins package files and
target binaries. The
current parser accepts any object for `plugins` and ignores its contents; the
strict shape is proposed, not implemented.

Windows: each entry of `windows` accepts `label`, `title`, `url`, `width`,
`height`, `visible` (default `true`), and the chrome and state fields of
[window chrome and state](#window-chrome-and-state-p5a): `minWidth`,
`minHeight`, `center`, `backgroundColor`, `titleBarStyle`, `hiddenTitle`,
`theme`, `state` and `preventOverflow`. Every entry opens at start, in
`tureen dev` and in packaged apps; an entry with `"visible": false` opens
hidden and loads its page. `window.show` and `window.hide` change the
visibility without closing the window, and `window.create` accepts
`visible` and the same chrome fields. They need `window:modify`
(`window:create` for `window.create`) with the usual `window` scope of
labels; no default grant changes. In `tureen dev` with a dev server,
`window.create` loads its page from the dev server origin, as the `windows`
entries do. Mobile runtimes open the first entry only and ignore `visible`;
`window.show` and `window.hide` are desktop operations (`E_UNSUPPORTED`
elsewhere).

Phase 4 and 5 status: `frontend` accepts `root`, `devServer` (`vite` or
`none`), `devUrl`, `dist` (a relative path inside the project; default:
`root`) and `buildCommand` (one line, at most 1024 bytes, run with `sh -c` by
`tureen build`). `devCommand` is **not implemented**: `tureen dev` starts
Vite itself. `tureen doctor` reports validation errors with a fix
([DEVELOPER_EXPERIENCE](../product/DEVELOPER_EXPERIENCE.md#implementation-status-phase-4)).
`bundle` is parsed as an object and `tureen build` stages it: `externalBin`
holds up to 256 project-relative executable files, `resources` up to 256
project-relative files or directories, `icon` is a project-relative `.icns`,
`copyright` is one line and `macos` holds `minimumSystemVersion` (default
`11.0`) and `category`. Unknown keys are errors; every path is relative, has
no `..`, is not `.`, and must exist when the build runs; a symbolic link that
leaves the project is refused. `tureen build` copies `externalBin` next to the
staged executable with mode `0755`, `resources` under `Contents/Resources` on
macOS (the app root elsewhere) keeping the project-relative path, and the icon
into `Contents/Resources`. Sidecar extension binaries are staged separately
under `sidecars/<plugin>/` from locked plugin packages; see
[PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#build-staging-and-platform-signing)
(**not implemented**). On macOS the `Info.plist` gets
`CFBundleDisplayName`, `CFBundleIconFile`, `LSMinimumSystemVersion`,
`LSApplicationCategoryType` and `NSHumanReadableCopyright`. `tureen doctor`
reports missing paths and external binaries without the executable bit. The
`path` module's `path.executableDir` and the `$EXEDIR` scope variable name the
executable's directory; `$RESOURCE` still resolves to `Contents/Resources`
inside a macOS bundle. The published JSON Schema is **not implemented** yet.

Phase 6 status: `modules` holds settings that are not permissions, for the
three modules that need them. Unknown modules and keys are errors.

```jsonc
"modules": {
  "process": { "commands": { "render": {
    "program": ["$EXEDIR/ffmpeg", "$RESOURCE/bin/ffmpeg", "ffmpeg"],  // first executable candidate wins
    "allowOverride": true,                     // process.setProgramOverride may replace the program
    "args": [
      "-hide_banner", "-y",
      { "group": "video", "max": 64, "min": 1, // repeated block; max defaults to 128
        "item": ["-ss", { "regex": "[0-9.]+" }, "-t", { "regex": "[0-9.]+" }, "-i", { "path": "read" }] },
      { "block": "crf", "item": ["-crf", { "regex": "[0-9]+" }] },       // zero or one row
      { "block": "bitrate", "item": ["-b:v", { "regex": "[0-9]+k" }] },
      "-filter_complex", { "path": "write" },
      { "group": "maps", "max": 2, "item": ["-map", { "regex": "^\\[[a-z]+\\]$" }] },
      { "block": "faststart", "item": ["-movflags", "+faststart"] },     // "required": true makes it mandatory
      { "path": "write" }
    ],
    "exclusive": ["crf", "bitrate"],            // at most one of these blocks per call
    "env": { "LC_ALL": "C" }, "inheritEnv": ["HOME"], "cwd": "/tmp"
  } } },
  "deeplink": { "schemes": ["notes"], "singleInstance": true },
  "updater": { "endpoint": "https://updates.example.com/notes.json", "pubkeys": ["RW..."] }
}
```

A template item is a literal, a typed value (`enum`, `regex`, `path`), a
`group` or a `block`. The caller supplies `args` (scalar values for the
top-level typed items, in template order), `groups` (group name to an array
of rows) and `blocks` (block name to one row). A row holds the values for the
group's typed items; literals, names and structure come from the manifest.
Groups and blocks cannot nest, a group appears once and a block appears once.

Constraints: a group takes up to `max` rows (1-128, default 128) and at
least `min` (default 0); a block is skipped unless its key is present, and is
an error to omit when `"required": true`. A row with no values (`[]`) is
valid for an item template made of literals. `exclusive` lists blocks of
which a call provides at most one. Every value follows the same enum, regex
and path rules as a scalar; a path is checked with `allow_path` after
`resolve_path`. Caps: 1024 argv entries in total, 8192 bytes per argument and
1 MiB of arguments. Unknown groups or blocks, wrong row widths, duplicate
names and cap overflows are errors.

`process.run` captures stdout and stderr (each at most 16 MiB). With
`stdoutFile` (a path with `fs:write`), stdout goes to that file instead, the
result reports `stdoutFile` and `stdout` is empty; binary output is never
decoded as UTF-8. Without `stdin` the command reads `/dev/null`.
`process.spawn` always opens a stdin pipe: a command that reads standard
input blocks until the page calls `process.write` or closes the pipe with
`close: true`. `process.kill` sends `term` or `kill` (default) to the process
group.

The environment holds the declared `env`, the `inheritEnv` names and a small
base (`HOME`, `TMPDIR`, `LANG`, `LC_ALL`) when present and not overridden.
`PATH` is not implicit; declare `inheritEnv: ["PATH"]` when a command needs
it. A command runs in the declared absolute `cwd`, or in the app data
directory. macOS (and glibc 2.29 or newer) changes the child's directory
before exec; other POSIX hosts keep the runtime's working directory. The dev
runtime refuses a reload that changes `modules` and asks for a restart.

`program` is one candidate or an array of 1 to 16. A candidate is an
absolute path, a path under `$EXEDIR`, `$RESOURCE` or `$APPDATA`, or a bare
program name without separators. Only those three variables expand; `$HOME`,
`$DOCUMENT` and the other scope variables are manifest errors in a program.
A bare name is looked up in the runtime's `PATH`, and relative `PATH` entries
are ignored. The runtime uses the first candidate that is an existing,
executable regular file, and logs skipped candidates at `info` level. A
build lists the bundled executable first and the bare name last, so the same
manifest works in `tureen dev`, where the staged path is usually absent, and
in a packaged app. **VERIFIED** on macOS by
[`process_program_resolution`](../../runtime/tests/test_modules.cpp); the
Linux path is the same POSIX code but was not run in this phase
(**UNVERIFIED**).

A command with `"allowOverride": true` accepts
`process.setProgramOverride({ command, path })` and
`process.clearProgramOverride({ command })`, both with permission
`process:configure`. The path must be absolute, name an existing regular,
executable file and be in the calling window's `fs:read` scope; the user's
dialog pick creates that grant. The runtime follows symlinks and stores the
canonical path. Overrides are app-global, never per project. They live
in `<app data>/.tureen/program-overrides.json`: the directory is mode `0700`
and the file `0600`. The file is outside every page-writable scope: the
runtime registers the directory as a private path, so `fs` and the asset
routes deny it with `reserved-path` even when a capability allows
`$APPDATA/**`. The file holds
`{"version": 1, "overrides": {"<command>": "<canonical path>"}}`, at most 256
entries and 1 MiB. A malformed, oversized, duplicate-key, unknown-shape or
over-cap file is ignored with a log line and is never trusted. Writes use a
temporary file in the same directory, `fsync` and `rename`. `prepare()`
prefers a valid override; a missing or non-executable override is ignored
and logged, and the manifest candidates run. Setting or clearing an
override writes an `info` record with the command and path to the app log.
The page cannot supply a program path through any other operation. The
permission is not part of the default capability, so an app that does not
need the setting never grants it. **VERIFIED** by
[`process_program_override`](../../runtime/tests/test_modules.cpp) and
[`process_program_override_private_path`](../../runtime/tests/test_modules.cpp).

## Versioning and stability

- Semantic Versioning for the CLI, runtime and every `@tureen/*` package; they
  are released together with the same version number until 1.0.
- Every operation has `stability`: `experimental`, `stable`, `deprecated`.
  Stable operations are not removed before the next major version.
- The IPC wire protocol carries a version; a runtime rejects incompatible SDKs
  with a clear error instead of misbehaving.
- The plugin C ABI has its own version, described in
  [PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#abi-stability). Sidecar packages declare
  their sidecar protocol ABI (`abi`) and minimum runtime version; the
  handshake rejects mismatches before any call is dispatched
  ([PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#development-loop-and-version-negotiation)).

## Documentation generation

Reference docs, `llms.txt` and agent-oriented command docs are generated from
operation definitions and checked in CI for drift.
