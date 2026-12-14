# Parity implementation plan

Status: **Draft** (2026-12-12). Tracks the runtime and CLI work needed to port
the Short Editor Tauri app without losing user-visible behavior. The review
that produced this list is outside this repository; the durable parts are
recorded here and in [FEATURE_PARITY](../../specs/product/FEATURE_PARITY.md).

## Goal

Implement the missing host capabilities in Tureen, as general primitives
rather than app-specific operations:

1. Process command templates that can repeat blocks and include optional
   blocks, with binary output, signals, cwd and environment.
2. Bundled external binaries and resources, plus a user-selected program
   override.
3. A local-file asset protocol with HTTP Range, HEAD and MIME.
4. Persistent file grants, including grants from drag-and-drop.
5. A cancellable window close gate.
6. Window chrome, window state restore and custom-titlebar dragging.
7. Menu roles, item and submenu updates, menu event routing, drag enter/over/
   leave events, system accent, open/reveal, and Tauri feature detection.
8. macOS build metadata, signing, notarization, release artifacts and
   migration mappings.

The app's own port is a separate repository and is out of scope here. The
runtime features must be usable by any app.

## Branch, worktree and index

- Branch: `feat/tauri-parity-apis`.
- Worktree name: `tauri-parity-apis`.
- CodeGraph: `.codegraph/` is initialized locally and self-ignored. Run
  `codegraph explore "<symbols or question>"` before a grep/read loop. See
  [CODEMAP](CODEMAP.md).

## How a phase runs

1. The orchestrator writes a phase brief in this file and assigns it.
2. The implementor reads this file, queries CodeGraph, and changes only the
   files listed for that phase. If a shared file must change, say so in the
   handoff instead of editing another phase's area.
3. The implementor runs the focused tests and then the full suite.
4. The implementor does not commit or push. The orchestrator reviews the diff,
   regenerates generated files, runs the checks, and commits.
5. A phase is done only when its acceptance list passes and the handoff names
   the remaining risks.

## Cross-cutting rules

- Operation schemas live in `runtime/ops/*.json`. Never edit
  `runtime/src/generated/`, the generated SDK files, or `docs/reference/`.
  Run `cmake --build build --target generate`.
- Every new behavior needs a test. Security-relevant code (paths, grants,
  process argv, scheme serving, close handling) needs negative tests.
- Keep argv declarative. No free-form argument arrays from the page.
- Do not widen fs scopes to make a feature work. Use grants.
- A persisted grant or a program override must not be writable by the page
  through its fs scope. Store it where the runtime denies page access, or add
  an explicit reserved-path denial.
- Platform behavior that cannot be implemented returns `E_UNSUPPORTED` and is
  documented; do not silently approximate a security control.
- Update `CHANGELOG.md` under `Unreleased` for user-visible changes.
- Update the relevant spec in the same phase: `API_DESIGN`, `SECURITY_MODEL`,
  `FEATURE_PARITY`, `configuration.md`, `packaging.md`, `migrating.md`.
- English, active voice. Mark evidence **VERIFIED**, **REPORTED** or
  **UNVERIFIED** when a claim needs it.

## Phases

| Phase | Scope | Depends on | Status |
|---|---|---|---|
| P0 | Branch, worktree, CodeGraph, baseline build, this plan | — | done |
| P1 | Process templates, binary output, signals, cwd, env | P0 | done |
| P2 | Asset protocol with Range and PAL request headers | P0 | done |
| P2b | Dev-only asset fallback for media on the Vite origin | P2 | done |
| P3a | Bundle manifest, resources, icon/plist, `$EXEDIR`, doctor | P1 | done |
| P3b | Program candidates and the user program override | P3a | done |
| P4a | Persistent grants and drop grants | P2 | done |
| P4b | Cancellable window close guard | P4a | done |
| P5a | Window chrome and state restore | P4b | done |
| P5b | Custom-titlebar `startDragging` | P5a | done |
| P6a | Menu roles, item and submenu updates, event routing | P5b | done |
| P6b | Drag events, accent, open/reveal, Tauri detection | P6a | done |
| P7 | macOS distribution and migration mappings | P3b, P6b | done |
| P8 | Integration, regeneration, docs checks, review | all | done |

P2 and P3a can run in parallel: their primary files do not overlap. P2b
follows P2. P3b follows P3a. P4a follows P2; P4b follows P4a. P5a follows
P4b; P5b follows P5a. P6a follows P5b; P6b follows P6a. P7 follows P3b and
P6b. The orchestrator serializes `generate`, full builds and commits.

## P1 — Process command templates and I/O

### Goal

Make one declared process command cover a render argv that varies in length
and shape. Today `prepare()` requires the caller's `args` count to equal the
number of non-literal template args, and every value is one string. The app
needs repeated input blocks, an optional audio block, one of two rate-control
blocks, and a maps block.

### Design

Extend `ModuleConfig::Arg` and the manifest parser:

- A template item is one of:
  - a literal string;
  - a typed value (`enum`, `regex`, `path`);
  - `{ "group": "name", "max": N, "item": [ ... ] }`, a repeated block;
  - `{ "block": "name", "item": [ ... ] }`, a zero-or-one block.
- `group.max` defaults to 128. A group must appear exactly once in the
  template by name. A block appears at most once by name.
- Optional `"min": N` on a group controls the minimum number of rows
  (default 0). A required block uses `"required": true`.
- Optional `"exclusive": ["audio", "silent"]` on the command rejects calls
  that provide more than one block from the list. Use it for CRF vs bitrate
  only if the template needs both blocks; otherwise keep them as two commands.

Caller parameters:

- `args`: scalar values in template order, as today.
- `groups`: object mapping a group name to an array of rows; each row is an
  array of values for the group's item template.
- `blocks`: object mapping a block name to one row of values; an absent key
  skips the block.
- Every value is validated by the same enum/regex/path rules as scalars.
  Path values are checked with `allow_path` after resolution.
- Caps: total argv 1024, per-arg 8192 bytes, total 1 MiB, group rows 128,
  blocks one row. The op schema's current `args` cap (64) and per-arg cap
  (4096) must be raised to the new limits.

The walker in `prepare()` consumes one scalar per typed template item, or
splices the group/block rows at that position. It must reject:

- missing or extra scalar values;
- unknown group or block names;
- a group row with the wrong number of values;
- a block provided twice or a missing required block;
- an exclusive combination;
- any cap overflow.

The command's `program` remains a single string in P1; P3 adds candidates.

### I/O and lifecycle

- `process.run`: add `stdoutFile` (a path with `fs:write`). Redirect stdout to
  that file, return `stdout: ""`, and include the path in the result. Keep the
  16 MiB text cap for the default mode. This is the waveform path: raw s16le
  PCM must not pass through UTF-8 decoding.
- `process.kill`: add `signal: "term" | "kill"`, default `"kill"`. Send the
  signal to the process group. The app sends `term`, waits, then `kill`.
- macOS cwd: call `posix_spawn_file_actions_addchdir_np` under `__APPLE__`
  and under glibc 2.29+. Keep the fallback documented.
- Environment: add a small default base environment (`HOME`, `TMPDIR`,
  `LANG`, `LC_ALL`) when present and not overridden. Do not add `PATH`
  implicitly; a command that needs it declares `inheritEnv: ["PATH"]`.
- Stdin: `process.write({ close: true })` already closes the pipe. Document
  that a spawned command reading stdin blocks until the page writes or closes
  it; `process.run` without `stdin` gets `/dev/null`.

### Files

Primary:

- `runtime/src/modules/std_modules.h`
- `runtime/src/modules/std_modules.cpp`
- `runtime/src/modules/process_module.cpp`
- `runtime/ops/process.json`
- `runtime/tests/test_modules.cpp`
- `specs/core/API_DESIGN.md` (process section)
- `CHANGELOG.md`

Secondary after regeneration:

- `sdk/api/src/api.ts`, `commands.ts`, `events.ts`
- `docs/reference/process.md`

### Acceptance

- Manifest tests: a valid group/block command; unknown key; bad `max`;
  duplicate group; exclusive violation.
- Prepare tests: 0, 1, max and over-max rows; each value kind; denied path
  inside a group; wrong row width; total caps.
- Real POSIX tests on macOS: a repeated-argv command with 20+ rows;
  `stdoutFile` round trip with non-UTF-8 bytes; `term` then `kill`;
  `pwd` in a declared cwd; `env` output contains declared and base values.
- `process.run` and `process.spawn` both accept groups and blocks.
- Full `ctest` passes.

## P2 — Asset protocol

### Goal

Serve local files to the WebView with Range support so `<video>` can seek
without loading the file into a blob.

### Design

- URL: `tureen://app/__tureen/file?path=<percent-encoded absolute path>`.
- Add `const char *tureen_pal_scheme_header(tureen_scheme_request *, const char *)`
  to `runtime/include/tureen/pal.h`. Implement it on macOS from
  `WKURLSchemeTask.request.allHTTPHeaderFields`; on GTK and Windows use the
  platform request headers, or return `nullptr` when unavailable.
- Route `file` under the existing `/__tureen/` prefix in
  `Runtime::handle_scheme`. Do not fall through to packed assets.
- Resolve the path, require `fs:read` for the calling window, reject
  directories and non-regular files, and open without following a swapped
  symlink. Serve `GET` and `HEAD`.
- Parse `Range: bytes=start-end`, `bytes=start-`, `bytes=-suffix`. Return
  `206` with `Content-Range`, `Content-Length` and `Accept-Ranges: bytes`;
  `416` with `Content-Range: bytes */<size>` for an unsatisfiable range.
  Return `200` with `Accept-Ranges` otherwise. Correct MIME by extension;
  unknown types use `application/octet-stream`.
- Stream responses above 16 MiB instead of refusing or buffering them; a
  rangeless GET is a `200` with the full `Content-Length` (WebKitGTK's media
  loader starts without Range).
- Add a hand-written `assetUrl(path: string): string` in `sdk/api/src/core.ts`
  and export it from the SDK entry point. Keep URL formatting synchronous;
  authorization stays in the scheme handler.
- In `cli/shims/tauri/src/core.ts`, make `convertFileSrc` return
  `assetUrl(path)` and make `loadFileSrc` an alias. The browser fallback stays
  blob-based.
- Dev: the page origin is `http://127.0.0.1:<port>`. Test a `tureen://`
  subresource from that origin. If WebKit blocks it, add a dev-only loopback
  route or a Vite middleware backed by the CLI control socket. Do not add a
  production listener.

### Files

Primary:

- `runtime/include/tureen/pal.h`
- `runtime/src/core/runtime.cpp`
- `runtime/src/pal/macos/pal_cocoa.mm`
- `runtime/src/pal/linux/pal_gtk.cpp` and `runtime/src/pal/windows/pal_win.cpp`
- `runtime/tests/fake_pal.cpp`, `fake_pal.h`, `test_runtime.cpp`
- `sdk/api/src/core.ts`
- `cli/shims/tauri/src/core.ts`
- `specs/security/SECURITY_MODEL.md`
- `specs/core/API_DESIGN.md`
- `CHANGELOG.md`

### Acceptance

- `200`, `206`, `416`, `HEAD`, unknown MIME, missing file, directory,
  denied path, revoked grant, symlink swap, large-file seek.
- `convertFileSrc` returns a URL that the scheme handler accepts.
- Dev-origin behavior is recorded in the phase handoff; if it needs a
  fallback, the fallback is behind `tureen dev` and production opens no
  socket.
- CSP documentation says `media-src 'self'` and `img-src 'self'` must remain.

## P2b — Dev-only asset fallback

The macOS 27 probe in P2 established that a page on
`http://127.0.0.1:<port>` loads `tureen://` images and `<video>`/`<audio>`
subresources, with Range from the first media request. GTK and WebView2 are
unverified, so the dev runtime keeps a fallback for engines that block the
subresource.

Design:

- `tureen-dev-runtime` starts a loopback HTTP listener bound to
  `127.0.0.1:0` with a random port. It serves `GET` and `HEAD`
  `/__tureen/file?path=...` with the same Range, MIME and `fs:read` checks
  as the scheme route. The listener exists only in the dev runtime;
  production opens no socket.
- The listener accepts only requests carrying a random per-session token in
  a header or path prefix. A loopback port is reachable by any local
  process, so the token is the authorization boundary in addition to
  `fs:read`.
- The injected dev bridge exposes the asset origin and token to the page.
  `assetUrl(path)` returns the loopback URL in dev and the `tureen://app`
  URL in production.
- Allow the Vite origin in CORS and `Cross-Origin-Resource-Policy`.
- Tests: dev asset route with Range, denied path, missing token; a
  production build has no listener.

## P3 — Bundling, resources and program override

### Goal

A built app carries its own ffmpeg/ffprobe and resources, and a user can pick
a different ffmpeg without weakening the argv model.

### Design

- Manifest `bundle`:
  - `externalBin`: project-relative executables, copied next to the staged
    executable (`Contents/MacOS` on macOS).
  - `resources`: project-relative files or directories, copied under the
    resource directory (`Contents/Resources` on macOS), preserving relative
    paths.
  - `icon`: `.icns` on macOS.
  - `copyright`: `NSHumanReadableCopyright`.
  - `macos.minimumSystemVersion`: `LSMinimumSystemVersion`.
  - `macos.category`: `LSApplicationCategoryType`.
- Validate every bundle path: relative, no `..`, exists at build time.
- `app_dirs.cpp`: add `$EXEDIR` (the executable's directory) to
  `scope_variables`. Add `path.executableDir` to `runtime/ops/path.json`.
  `$RESOURCE` already resolves to `Contents/Resources` on macOS.
- `process` commands: allow `"program"` to be a string or an array of
  candidates. Expand `$EXEDIR`, `$RESOURCE` and `$APPDATA`; a bare name is
  resolved in `PATH`; the first existing executable wins. In dev, the bare
  fallback is used; in a build, the bundled candidate is first.
- Program override:
  - A command opts in with `"allowOverride": true`.
  - `process.setProgramOverride({ command, path })` and
    `process.clearProgramOverride({ command })`, permission
    `process:configure`.
  - Store overrides in a runtime-private file, mode 0600, not readable or
    writable through the page's fs scope. Validate an absolute, regular,
    executable path. The app calls this after a user picks the binary; the
    pick is the consent.
  - `prepare()` uses the override before the manifest candidates. Audit the
    change at `info` level.
- `cli/src/build.cpp`: read `bundle`, stage the files, write the plist keys,
  and include bundle paths in `tureen build --json` output.
- `tureen doctor` checks that every declared bundle path exists and that
  external binaries are executable.

### Files

Primary:

- `runtime/src/core/manifest.h`, `manifest.cpp`
- `runtime/src/core/app_dirs.cpp`, `app_dirs.h`
- `runtime/src/modules/std_modules.h`, `std_modules.cpp`, `process_module.cpp`
- `runtime/ops/process.json`, `runtime/ops/path.json`
- `cli/src/build.cpp`, `cli/src/commands.cpp` (`doctor_main`)
- `runtime/tests/test_modules.cpp`, `runtime/tests/cli/`
- `specs/product/FEATURE_PARITY.md`
- `docs/guides/configuration.md`, `docs/guides/packaging.md`,
  `docs/guides/migrating.md`
- `CHANGELOG.md`

### Acceptance

- Manifest tests: every bundle field, absolute path rejection, `..`
  rejection, unknown key.
- Build staging test with a fake runtime artifact: executable bit, layout,
  resources, plist keys, icon.
- Program resolution: candidate order, `$EXEDIR`, PATH fallback, missing
  candidate, denied path, override set/clear, override file mode.
- `tureen doctor` reports missing and non-executable bundle paths.

## P4 — Persistent grants and close guard

### Goal

A project reopened after a restart can read its media without re-picking it,
and closing a dirty window asks the page first.

### Persistent grants

- `dialog.open` and `dialog.save` gain `persist: true` (default false).
  Persisted grants are stored per window label with `path`, `access`,
  `recursive`, `addedAt`.
- `dragdrop.enable` gains `grant: "none" | "session" | "persistent"`
  (default none). When enabled, a user drop adds the grant before the drop
  event is emitted.
- Load the grants file at startup, before the first window. Resolve symlinks
  again at use time. Deny rules still win.
- `dialog.listGrants` reports persisted grants and `addedAt`;
  `dialog.revokeGrant` deletes the persisted entry.
- Store the file under a runtime-private path, or add a reserved-path denial
  so the page cannot write it even when `$APPDATA/**` is in its fs scope.
  Cap at 1024 grants; a malformed or oversized file is ignored with a log
  line, not trusted.
- Apply persisted grants only to windows created from `windows[]` at
  startup, never to a label later claimed through `window.create`. A dynamic
  window gets session grants only. Key the store by app id and manifest
  label.
- Add a fuzz target for the grants file.
- **Private paths.** Add `Runtime::add_private_path` and make
  `Runtime::check_scope` deny an `fs`/`path` check whose resolved value is
  under a private path, even when an allow rule matches. Register
  `$APPDATA/security` before the modules. The grants file, the process
  override file and any future runtime-owned state live there; `fs` and the
  asset routes cannot read or write them.
- **File shape.** `{ "version": 1, "windows": { "<label>": [ { "path",
  "access", "recursive", "addedAt" } ] } }`. Load before the first window,
  apply only to windows created from `windows[]`, and keep the in-memory
  grant ids. A malformed file is ignored with a log line. Write 0600
  atomically with a 0700 directory.
- **Window origin.** `WindowOptions` gains `from_manifest` (false by
  default); the release and dev hosts set it for manifest windows, and
  `window.create` never does. Persisted grants are applied only to those
  windows.

### Close guard

- `window.setCloseGuard({ enabled })` (`window:close`, window scope).
- When enabled, the native close button, `window.close`, `Cmd+W` and app
  quit emit `window.close-requested` and keep the window open.
- The page answers with `window.close({ force: true })` to close, or
  `window.cancelClose()` to stay. Coalesce a second request while one is
  pending. Do not time out.
- PAL: add a close-request callback with a return value (macOS
  `windowShouldClose:`, GTK delete-event, Windows `WM_CLOSE`).
- `tureen_pal_quit` must close windows through the same gate. If any window
  refuses, quit is cancelled.
- Shim: `onCloseRequested` enables the guard and bridges the event;
  `destroy()` calls `close({ force: true })`; `close()` keeps Tauri
  semantics.

### Files

Primary:

- `runtime/src/core/runtime.cpp`, `runtime.h`, `policy.h`
- `runtime/src/modules/desktop_modules.cpp`
- `runtime/include/tureen/pal.h`, `pal_modules.h`
- `runtime/src/pal/macos/pal_cocoa.mm`, `pal_cocoa_modules.mm`
- `runtime/src/pal/linux/pal_gtk.cpp`, `runtime/src/pal/windows/pal_win.cpp`
- `runtime/ops/window.json`, `dialog.json`, `dragdrop.json`
- `runtime/tests/fake_pal.cpp`, `fake_pal_modules.cpp`, `test_modules.cpp`
- `runtime/fuzz/` (grants file)
- `cli/shims/tauri/src/window.ts`, `plugin-dialog.ts`
- `specs/security/SECURITY_MODEL.md`, `specs/core/API_DESIGN.md`
- `CHANGELOG.md`

### Acceptance

- Restart persistence, revoke, symlink swap, malformed file, cap, deny wins,
  drop grant, no silent widening.
- A window cannot read or write the grants file through `fs`.
- Close guard: close button, save/discard/cancel, `Cmd+Q` with a dirty
  window, force close, app quit cancelled.
- Full `ctest` passes.

## P5 — Window chrome, state and dragging

### Goal

The editor keeps its 52 px custom titlebar, black background, minimum size
and window geometry across restarts, and the top bar drags the window.

### Window chrome

- `WindowSpec` and `window.create` gain `minWidth`, `minHeight`, `center`,
  `backgroundColor`, `titleBarStyle` (`visible|hidden|overlay`),
  `hiddenTitle`, `theme` (`system|light|dark`), `state` (bool) and
  `preventOverflow` (bool).
- `manifest.cpp` parses them and rejects unknown keys.
- PAL `tureen_window_desc` gains the same subset. macOS:
  `NSWindowStyleMaskFullSizeContentView`,
  `titlebarAppearsTransparent`, `titleVisibility = Hidden`,
  `contentMinSize`, `backgroundColor`, `underPageBackgroundColor`, and
  `NSApp.appearance`.
- GTK and Windows map min size and background; overlay titlebar and theme
  return `E_UNSUPPORTED` or a documented approximation.

### Window state

- `state: true` stores `x`, `y`, `width`, `height`, `maximized` in
  `$APPDATA/window-state.json`, per label.
- Apply before first show; save debounced on move, resize and close.
- Clamp off-screen positions to the visible frame; validate the file.
- Add PAL get/set position and maximize/is-maximized. For parity, include
  `visible`, `fullscreen` and `decorations` in the file if the platform can
  report them.
- A maximized window saves its last normal geometry plus
  `maximized: true`; AppKit's `isZoomed` also reports Fill, so a window that
  merely fills the visible frame may be saved as maximized (Tauri does the
  same). The restore keeps the normal size, and dragging it unzooms.

### Dragging

- `window.startDragging` (`window:modify`), PAL
  `tureen_pal_window_start_drag`.
- macOS: `performWindowDragWithEvent:` with the current event, the wry
  approach.
- macOS: a zoomed window is unzoomed before the drag, and preventOverflow
  does not clamp the frame while the drag is in flight; changing the frame
  during a window-server drag ends it and snaps the window back.
  `performWindowDragWithEvent:` returns immediately and may not deliver a
  mouseUp, so a short timer polls `NSEvent.pressedMouseButtons` and ends the
  drag state on release (invalidated when the window closes).
- Add a small init script in the Tauri shim that binds `mousedown` on
  `[data-tauri-drag-region]` and calls the op. Test `-webkit-app-region`
  first; if WKWebView supports it, the op is the fallback.

### Files

Primary:

- `runtime/src/core/manifest.h`, `manifest.cpp`
- `runtime/src/core/runtime.cpp`, `runtime.h`
- `runtime/include/tureen/pal.h`
- `runtime/src/pal/macos/pal_cocoa.mm`
- `runtime/src/pal/linux/pal_gtk.cpp`, `runtime/src/pal/windows/pal_win.cpp`
- `runtime/ops/window.json`
- `runtime/tests/test_pal_cocoa.mm`, `test_modules.cpp`
- `cli/src/migrate.cpp`
- `cli/shims/tauri/src/window.ts`
- `docs/guides/configuration.md`, `docs/guides/migrating.md`
- `CHANGELOG.md`

### Acceptance

- Manifest and PAL desc tests for every field.
- macOS NSWindow assertions for style, min size, background, title visibility
  and appearance.
- State: first run, restore, off-screen clamp, multi-monitor, corrupted
  file.
- Drag: custom top bar moves the window; native titlebar is not the only
  draggable strip.
- Migration maps the new fields.

## P6 — Menu, drag events, accent, open/reveal, detection

### Menu

- Add `role` to menu items: about, services, hide, hideOthers, showAll, quit,
  close, minimize, zoom, fullscreen, undo, redo, cut, copy, paste, selectAll.
  macOS maps to selectors on `NSApp` or the first responder; other platforms
  approximate or skip.
- Add an `app` role that merges custom items (Settings, About) with the
  standard hide/quit items instead of prepending a second app menu.
- Add `menu.setItem({ id, label, enabled, checked, accelerator })`.
- Add submenu mutation: `menu.setSubmenuItems({ id, items })` or
  add/remove/insert. Open Recent must update without rebuilding the whole
  window menu.
- Route clicks: the runtime already emits `menu.click`. Keep that event and
  make the Tauri shim's `Menu.onMenuEvent` and item actions work. The app's
  own `menu-action` bridge is a port-side change; document it.
- Update `cli/shims/tauri/src/menu.ts` so `PredefinedMenuItem` emits roles
  instead of `document.execCommand`, and drop the Tauri app submenu when
  mapping.

### Drag events

- PAL drag destination gains enter, over and leave callbacks.
- Emit `dragdrop.enter`, `dragdrop.over`, `dragdrop.leave`; paths may be
  empty. Keep `dragdrop.drop` after grants.
- Shim `onDragDropEvent` maps the four events to Tauri's
  `enter|over|leave|drop` payload shape.

### Accent, open/reveal and detection

- `os.accentColor` returns `{ accent: "#RRGGBB" | null }`, permission
  `os:read`. macOS `NSColor.controlAccentColor` converted to sRGB; Windows
  `UISettings`; Linux null or the libadwaita accent.
- `shell.open` gains a `path` argument for an existing file or folder
  (`shell:open`); `shell.reveal({ path })` uses
  `activateFileViewerSelectingURLs` on macOS, xdg-open/portal on Linux and
  `explorer /select` on Windows. Restrict to existing paths; no shell.
- The bridge defines a minimal `window.__TAURI_INTERNALS__` (invoke,
  metadata, transformCallback) when absent. Do not expose `window.__TAURI__`.
  Document the boundary.

### Files

Primary:

- `runtime/src/modules/desktop_modules.cpp`
- `runtime/include/tureen/pal_modules.h`
- `runtime/src/pal/macos/pal_cocoa_modules.mm`
- `runtime/src/pal/linux/pal_gtk_modules.cpp` (or the matching file)
- `runtime/src/pal/windows/pal_win_modules.cpp`
- `runtime/ops/menu.json`, `dragdrop.json`, `os.json`, `shell.json`
- `runtime/src/js/bridge.js`
- `runtime/tests/test_modules.cpp`, `test_pal_cocoa.mm`
- `cli/shims/tauri/src/menu.ts`, `window.ts`, `plugin-opener.ts`
- `specs/core/API_DESIGN.md`, `specs/security/SECURITY_MODEL.md`
- `CHANGELOG.md`

### Acceptance

- Roles dispatch in a text field; dynamic label/enabled/checked update;
  Open Recent submenu replacement; no duplicate app menu.
- Drag enter/over/leave/drop with the expected payload.
- Accent value on macOS; null or documented value elsewhere.
- Open a file, open a folder, reveal an export; denied path rejected.
- `isTauri()` returns true under the shim.

## P7 — macOS distribution and migration

### Build

- Read `bundle.icon`, `bundle.copyright`,
  `bundle.macos.minimumSystemVersion` and `bundle.macos.category`; write
  `CFBundleIconFile`, `CFBundleDisplayName`, `LSMinimumSystemVersion`,
  `LSApplicationCategoryType`, `NSHumanReadableCopyright`.
- Copy the `.icns`; keep `THIRD_PARTY_NOTICES`.
- Add a `dmg` format via `hdiutil` (P1).
- Add codesign, hardened runtime, notarize, staple and zip steps behind
  explicit flags. Sign nested binaries before the `.app`.
- Add macOS release artifacts for `macos-arm64` and, if supported,
  `macos-x64`: `runtime/ci/release_outputs.sh`, `release_prepare.py`,
  `.github/workflows/release.yml`.
- Build on a real Mac and record evidence in `runtime/results/`.

### Migration

- `cli/src/migrate.cpp`: copy minWidth/minHeight/backgroundColor/
  titleBarStyle/hiddenTitle/theme/center/preventOverflow; map
  `bundle.externalBin` and `resources`.
- `cli/src/migrate_tauri.cpp`: map `Command::new_sidecar` to
  `bundle.externalBin` plus a process skeleton; map
  `register_uri_scheme_protocol` to the asset protocol when it serves local
  files; map `app.emit` to `event.emit`; remove stale "Linux only" claims.
- Add a migration fixture test that resembles the Short Editor
  `tauri.conf.json`, `Cargo.toml` and capabilities.
- Update `FEATURE_PARITY` statuses and the guides.

### Acceptance

- `tureen build --format app` produces a `.app` with the expected layout,
  plist keys, icon, notices and signed nested binaries (a fake signer is
  enough for the unit test).
- `tureen migrate --from tauri ... --report --json` maps the new fields and
  reports only the remaining gaps.
- Notarization and Gatekeeper evidence is marked **UNVERIFIED** until a
  Developer ID and a real Mac are available.

## P8 — Integration

1. Regenerate ops, SDK and reference docs.
2. Build and run `ctest` in full.
3. Run `scripts/check-public-content.sh`, `check-links.py` and
   markdownlint.
4. Update `CHANGELOG.md` and `FEATURE_PARITY`.
5. Review security-sensitive diffs: process argv, scheme route, grants file,
   close guard, program override.
6. Commit in phase-sized Conventional Commits with `-s`; do not push without
   the user's instruction.

### Completion (2026-12-12)

P0–P8 are implemented and committed on `feat/tauri-parity-apis`. Final
checks: generate clean (19 modules, 81 operations), `ctest` 42/42,
TypeScript typechecks for the SDK and shim, the bridge test, 145-file link
check, 144-file markdownlint and the public-content check on Linux bash 5.2
(macOS bash 3.2 lacks `mapfile`). Evidence:
[runtime/results/macos/p8.txt](../../runtime/results/macos/p8.txt).

The security-sensitive diffs were reviewed: process argv and caps, the
asset scheme, the grants and override stores, the close/quit gate, the
program override, open/reveal and `__TAURI_INTERNALS__`.

Deliberate differences and unverified items are listed in the phase notes:
GTK and Windows runtime behavior is **UNVERIFIED**, real Developer ID
signing/notarization/Gatekeeper is **UNVERIFIED**, a real GUI drag is
**UNVERIFIED**, and migration is tested against synthetic fixtures, not a
real Tauri app. `center` and `preventOverflow` default to `true` (Tauri
defaults to `false`); the guides document this.

## Out of scope

- Porting the Short Editor app itself.
- Plugins the app does not use: http, websocket, sql, global shortcut,
  autostart, deep link, single instance, updater, tray, positioner.
- Mobile hosts.
- Replacing the system WebView.
- A production localhost server.
- Free-form process argv.
