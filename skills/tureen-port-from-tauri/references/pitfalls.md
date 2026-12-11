# Pitfalls when porting from Tauri

Check each item before you report a port as done.

## Calls and names

- `invoke("save_note")` fails in Tureen: operation names need a module and a
  camelCase name (`notes.saveNote`). A name without a dot is rejected before
  dispatch.
- Tauri converts `snake_case` Rust parameters to `camelCase` keys unless the
  command has `rename_all = "snake_case"`. Keep the keys the page already
  sends; the report shows them in `params[].js`.
- Injected parameters (`State`, `AppHandle`, `Window`, `Webview`, `Request`)
  are not arguments. Do not add them to a schema.
- Plain `invoke` calls of SDK modules are fine, but prefer the namespaced
  functions (`fs.readTextFile({ path })`): they are typed.
- Every SDK operation takes **one object**: `fs.readTextFile({ path })`, not
  `readTextFile(path)`. The migrator's local functions keep the Tauri call
  shape only for the functions it lists.

## Files and paths

- Tureen `fs` takes absolute paths. Tauri's `baseDir` option does not exist:
  build the path from `await path.appDataDir()` and a separator.
- Tauri directory scopes like `$APPLOCALDATA` or `$DESKTOP` have no Tureen
  variable. Do not widen to `$HOME/**` to compensate.
- A non-recursive Tauri permission (`fs:allow-appdata-read`) covers direct
  children only: use `$APPDATA/*`, not `$APPDATA/**`.
- Paths from `dialog.open` and `dialog.save` are session grants. They end
  when the window closes; persisted scopes are not implemented.

## Permissions

- `core:default` grants a lot in Tauri. Tureen grants nothing by default.
  Add each permission when a call is denied, after reading
  `tureen permissions explain`.
- Unresolved capability inputs make `tureen migrate` withhold **all** grants.
  This is intentional. Do not copy a capability with a `deny` you could not
  translate.
- `event.emit` needs a scope listing each event name. `listen` needs none.
- App operations registered without a definition in `runtime/ops` skip the
  permission check. Validate their arguments in C++.

## Events

- Tauri allows `/` in event names; Tureen does not. Rename on both sides.
- Tureen's `listen` handler receives the payload. The migrator's local
  `listen` wraps it as `{ event, id: 0, payload }`; code that reads `id` gets
  `0`.
- Tureen's `listen` returns the unlisten function synchronously. Tauri's
  returns a promise. `await` on a function is harmless, so both work.

## Platforms

- Several modules are Linux only (`clipboard`, `dialog`, `http`, `menu`,
  `notification`, `shell`, `tray`, `updater`); `process` is Linux and macOS.
  On other platforms they fail with `E_UNSUPPORTED`. Check `platforms` in
  `runtime/ops/<module>.json` and feature-detect with `os.supports({ op })`.
- The page runs in the system WebView (WebKitGTK, WebView2, WKWebView), as in
  Tauri. CSS and API differences remain; test each target.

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
- `--write` refuses to replace existing outputs. Delete `tureen-port/`,
  `tureen.json` or the reports from a previous run deliberately, from a clean
  checkout, before running it again.

## Claims

- A successful `tureen migrate` means the analysis finished, not that the app
  works. Run it with `tureen dev` and `tureen test`.
- Do not tell the user Tureen is faster or smaller than Tauri unless you link
  a benchmark report.
