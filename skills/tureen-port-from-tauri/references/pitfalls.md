# Pitfalls when porting from Tauri

Check each item before you report a port as done.

## Calls and names

- `invoke("save_note")` from `@tureen/api` fails: operation names need a
  module and a camelCase name (`notes.saveNote`). The core shim's `invoke`
  instead looks the command up in `tureen-shim/commands.ts`. Do not mix the
  two `invoke` functions.
- `invoke("plugin:...")` rejects. Call the shim or the SDK module instead.
- Tauri converts `snake_case` Rust parameters to `camelCase` keys unless the
  command has `rename_all = "snake_case"`. Keep the keys the page already
  sends; the report shows them in `params[].js`.
- Injected parameters (`State`, `AppHandle`, `Window`, `Webview`, `Request`)
  are not arguments. Do not add them to a schema.
- Plain `invoke` calls of SDK modules are fine, but prefer the namespaced
  functions (`fs.readTextFile({ path })`): they are typed.
- Every SDK operation takes **one object**: `fs.readTextFile({ path })`, not
  `readTextFile(path)`. The shims keep the Tauri call shape; code you port
  into `commands.ts` may use either.

## Files and paths

- Tureen `fs` takes absolute paths. The fs shim resolves Tauri's `baseDir`
  option; code that calls the SDK directly must build the path from
  `await path.appDataDir()` and a separator.
- `convertFileSrc` has no asset protocol behind it. Use `loadFileSrc(path)`
  from the core shim, which returns a `blob:` URL.
- Tauri directory scopes like `$APPLOCALDATA` or `$DESKTOP` have no Tureen
  variable. Do not widen to `$HOME/**` to compensate.
- A non-recursive Tauri permission (`fs:allow-appdata-read`) covers direct
  children only: use `$APPDATA/*`, not `$APPDATA/**`.
- The app data directory does not exist on first run, and `$APPDATA/**`
  does not match `$APPDATA` itself. `fs.mkdir({ path, recursive: true })`
  creates only the folders inside the scope, so it fails with "Permission
  denied". Add `$APPDATA` to the `fs:write` scope, as Rust code that called
  `create_dir_all` needed.
- Paths from `dialog.open` and `dialog.save` are session grants. They end
  when the window closes; persisted scopes are not implemented.

## Permissions

- `core:default` grants a lot in Tauri. The migrator grants only
  `app:read`, `path:read`, `window:read` and `event:emit` for it. Remove what
  the app does not call; add each other permission when a call is denied,
  after reading `tureen permissions explain`.
- A Tauri `deny-*` becomes a `deny` of the whole Tureen permission. It can
  block calls that Tauri allowed (`fs:deny-write-file` denies all of
  `fs:write`). Narrow the scope of the allow instead if that breaks the app.
- Window permissions get a window scope with the capability's labels. A
  window that is not listed gets nothing.
- Unresolved capability inputs make `tureen migrate` withhold **all** grants.
  This is intentional. Do not copy a capability with a `deny` you could not
  translate.
- `event.emit` needs `event:emit`. An event scope is optional and restricts
  the names. `listen` needs none.
- App operations registered without a definition in `runtime/ops` skip the
  permission check. Validate their arguments in C++.

## Events

- Tauri allows `/` in event names; Tureen does not. The event shim replaces
  `/` with `.`; a native emitter or a direct SDK call must use the renamed
  name.
- Events that Rust emitted (progress, background tasks) stop arriving until
  the code that emits them is ported.
- The shim's `listen` handler receives `{ event, id, payload }`, as in
  Tauri. The SDK's `listen` passes only the payload.

## Platforms

- Several modules are Linux only (`clipboard`, `dialog`, `http`, `menu`,
  `notification`, `shell`, `tray`, `updater`); `process` is Linux and macOS.
  On other platforms they fail with `E_UNSUPPORTED`. Check `platforms` in
  `runtime/ops/<module>.json` and feature-detect with `os.supports({ op })`.
- The page runs in the system WebView (WebKitGTK, WebView2, WKWebView), as in
  Tauri. CSS and API differences remain; test each target.

## Pages and windows

- The Tureen CSP has no `'unsafe-inline'`. Inline `<script>` blocks of the
  built pages are moved to files only if `frontend.buildCommand` runs
  `tureen-shim/postbuild.mjs`. Inline event handlers (`onclick="..."`) are
  not moved: rewrite them.
- There is no SPA fallback. A window URL with a client route (`/settings`)
  needs a page at that path: `postbuild.mjs --route /settings/` copies
  `index.html`. Hash routes need nothing.
- Window decorations, transparency, size limits and positions are not
  implemented. The page cannot hide its title bar.
- A Tauri window with `visible: false` (other than the first) gets
  `"visible": false` in `tureen.json`: it opens hidden and keeps its page.
  `show()` and `hide()` call `window.show` and `window.hide`, which need
  `window:modify` with the window's label in the caller's window scope.
  The first window stays visible, because Rust setup code that showed it is
  not ported. See
  [hidden windows](../../../docs/guides/migrating.md#hidden-windows).
- Each window runs its own copy of `commands.ts`. State that Rust kept in
  `manage` and shared between windows must go to `localStorage`, the store
  module or events.
- Tauri delivers file drops without a permission; Tureen needs
  `dragdrop:receive`.

## Process

- There is no shell. `Command::new("sh").arg("-c")` and Tauri shell scopes
  with regex arguments become a declared command with fixed `program` and
  argument rules. Free-form command strings are not supported.
- Sidecars are not bundled. Declare an absolute path or a program on `PATH`
  and document the dependency.

## Generated files

- `tureen migrate --stubs` handlers return `E_UNSUPPORTED` until ported. Do
  not ship them unchanged.
- Never edit `runtime/src/generated/`, `sdk/api/src/` (except `core.ts`) or
  `docs/reference/` by hand; change `runtime/ops/*.json` and regenerate.
- `--write` refuses to replace existing outputs. Delete `tureen-shim/`,
  `tureen-port/`, `tureen.json` or the reports from a previous run
  deliberately, from a clean checkout, before running it again. Port work in
  `tureen-shim/commands.ts` is lost if you delete it: commit it first.

## Claims

- A successful `tureen migrate` means the analysis finished, not that the app
  works. `--check` passing means nothing is pending in the files, not that
  the app works. Run it with `tureen dev` and `tureen test`.
- Do not tell the user Tureen is faster or smaller than Tauri unless you link
  a benchmark report.
