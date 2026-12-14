# 0015. Local-file asset protocol

- Status: **Proposed** (2026-12-12)
- Date: 2026-12-12

## Context

Tauri's `convertFileSrc` returns an `asset://` URL that the WebView can
load with HTTP Range support. Tureen today serves packed assets from
`tureen://app` and exposes an IPC byte channel, but has no scoped local-file
route. The shim's `loadFileSrc` reads a whole file with `fs.readFile` and
returns a blob URL. A 10-minute video must not be loaded into memory to
seek it.

The WebView is the system WebView. On macOS, a custom scheme request is a
`WKURLSchemeTask`; its request headers are available, which is the missing
piece for `Range`. On GTK and Windows the platform request object exposes
headers, but the exact API differs.

## Options considered

1. **Blob URLs only.** Keeps the current code; cannot seek a large file
   without reading it, and the 256 MiB `fs.readFile` cap applies.
2. **A local HTTP server.** Familiar Range implementation; opens a
   listener, conflicts with the architecture and adds a local attack
   surface.
3. **A route on the existing app scheme.** Same origin as the page, no
   listener, reuses the scheme handler and the fs scope. The URL shape is
   new and public.
4. **A separate `tureen-asset://` scheme.** Cleaner separation; another
   scheme registration and CSP entry, and a second authorization path.

## Decision

1. **Route on the app scheme.**
   `tureen://app/__tureen/file?path=<percent-encoded absolute path>` is the
   only local-file URL. The runtime resolves the path, requires `fs:read`
   for the calling window, rejects directories and non-regular files, and
   opens without following a swapped symlink.
2. **GET and HEAD.** Support `Range: bytes=start-end`, `bytes=start-` and
   `bytes=-suffix`. Return `206` with `Content-Range`, `Content-Length`
   and `Accept-Ranges: bytes`; `416` with `Content-Range: bytes */<size>`
   for an unsatisfiable range; `200` with `Accept-Ranges` otherwise.
   MIME comes from the extension; unknown types are
   `application/octet-stream`.
3. **Headers from the PAL.** Add
   `tureen_pal_scheme_header(request, name)` to `pal.h`. macOS reads
   `WKURLSchemeTask.request.allHTTPHeaderFields`; GTK and Windows read the
   platform request headers. A platform that cannot expose headers returns
   null and the range test is skipped there.
4. **SDK helper.** `assetUrl(path)` is a hand-written synchronous helper in
   `sdk/api/src/core.ts`. It formats the URL only; authorization stays in
   the scheme handler. The Tauri shim maps `convertFileSrc` to it and makes
   `loadFileSrc` an alias. The browser fallback remains a blob.
5. **CSP.** The default CSP keeps `media-src 'self'` and `img-src 'self'`
   (plus `blob:`), so the route works without a custom CSP. An app that
   supplies its own CSP must keep `'self'` for those directives.
6. **Dev origin.** On macOS 27 a page served from
   `http://127.0.0.1:<port>` loads `tureen://` images and `<video>`/`<audio>`
   subresources, and the media loader sends `Range` from the first request
   (**VERIFIED** in
   [test_pal_cocoa](../../runtime/tests/test_pal_cocoa.mm)). GTK and WebView2
   are **UNVERIFIED**, so the fallback is a dev-only listener
   in `tureen-dev-runtime`, bound to `127.0.0.1:0`. It serves
   `/<session-token>/__tureen/file?path=...`, where the token is 128 random
   bits per dev session. A request without the token gets 403; the same
   `fs:read`, symlink, Range and streaming rules as the scheme route still
   apply. The runtime injects the origin and token into the dev page, and
   `assetUrl(path)` uses the loopback URL only when both globals are
   present. CORS allows the configured `TUREEN_DEV_URL` origin and responses
   carry `Cross-Origin-Resource-Policy: cross-origin`. Production opens no
   listener.
7. **Bounded responses.** A rangeless request for a file of any size returns
   `200` with `Accept-Ranges: bytes` and the full `Content-Length`; WebKitGTK's
   media loader starts with a rangeless GET (**VERIFIED** on WebKitGTK 2.54.2,
   where the previous `416` surfaced as `R1: Received 416 HTTP error code`).
   Responses above 16 MiB are not truncated or refused: the dev listener and
   the GTK/Cocoa scheme paths stream them from the file in bounded chunks
   (`tureen_pal_scheme_finish_stream` for the app scheme route; the Windows
   and Android response wrappers still assemble the body in memory).
   `Content-Range` and `Content-Length` describe the full requested range;
   only an unsatisfiable range returns `416`.

## Consequences

- Preview seek works without loading the file; the same route serves
  thumbnails and cached text PNGs.
- The route is same-origin with the page, so a page script can fetch any
  file in its fs scope. That is the same authority `fs.readFile` already
  gives it.
- The URL shape and the PAL header function are public; changing them
  breaks apps and shims.
- The asset protocol is not a new permission. It is `fs:read` plus the
  existing scope engine, which keeps one authorization path.
- The dev loopback listener is the only socket in the asset design. It is
  limited to `tureen-dev-runtime`, requires the per-session token in addition
  to `fs:read`, and is never linked into the release runtime or a
  `tureen build` artifact. The token is visible to the dev page (which
  already has the app's authority) and is kept out of logs and error
  messages.
- Windows and GTK need their own header and file-serving checks; a missing
  implementation returns `E_UNSUPPORTED`, not an unscoped response.
