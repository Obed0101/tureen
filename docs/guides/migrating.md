# Port a Tauri v2 or Electron project

Start with a clean checkout. Pass the project directory, not the path to
the configuration file. The command reads local files; it does not run
JavaScript, build hooks, Rust code or package managers.

```sh
tureen migrate --from tauri ./notes
tureen migrate --from electron ./editor --json
tureen migrate --from tauri ./notes --write
```

Without `--write`, stdout contains a JSON inventory, a Markdown report and a
unified diff. With `--json`, these are fields in one JSON object. Line numbers
start at one; zero means a file-level finding. A successful exit means the
analysis completed, not that the application has been ported.

With `--write`, the CLI creates `tureen.json`, `migration-report.json` and
`migration-report.md` in the project root and applies the previewed source
edits. Existing output files are not replaced. Each source edit is staged
beside its original before replacement; this is not a project-wide
transaction. Do not modify the tree concurrently. Check the diff after an
interruption and recover from your checkout before retrying.

## Tauri: quick path

```sh
tureen migrate --from tauri ./notes --report      # read-only inventory
tureen migrate --from tauri ./notes --write       # tureen.json, tureen-shim/, Vite alias
npm install && tureen dev                         # the unchanged frontend runs on the shims
# port each command in tureen-shim/commands.ts
tureen migrate --from tauri ./notes --check       # exit 0 when nothing is pending
```

With a Vite config at the project root, the frontend keeps its
`@tauri-apps/*` imports. `--write` wraps the exported config in
`withTureenShim`, which resolves every `@tauri-apps/api/*` and
`@tauri-apps/plugin-*` import, including imports inside dependencies, to a
TypeScript shim in `tureen-shim/`. The shims keep the Tauri call shapes and
call the [SDK](../../sdk/api/src/index.ts) modules; a copy of the SDK is in
`tureen-shim/sdk/`. What remains is the Rust side: one entry per
`#[tauri::command]` in `tureen-shim/commands.ts`.

Every report row and every finding of `--write` has a file, a line, a status
(`mapped`, `partial`, `manual`, `not-implemented` or `n.a.`), an action and a
link to the section of this guide that explains it. `not-implemented` rows
also carry a suggested issue title. Line `0` means the file as a whole.

`--write` creates these files and refuses to replace any of them:

| File | Contents |
| --- | --- |
| `tureen.json` | App, frontend, windows, CSP, `modules` and capabilities |
| `tureen-shim/*.ts` | Shims for `@tauri-apps/api/*` and `@tauri-apps/plugin-*` |
| `tureen-shim/config.ts` | Window labels and pages, so that shims know the current window |
| `tureen-shim/commands.ts` | One typed entry per command; each rejects until it is ported |
| `tureen-shim/vite.mjs`, `vite.d.mts` | `withTureenShim` and the alias list |
| `tureen-shim/postbuild.mjs` | Adapts built pages: inline scripts and window routes |
| `tureen-shim/sdk/` | The SDK sources the shims import |
| `migration-report.json`, `migration-report.md` | Every row, grouped by status |

## Configuration

| `tauri.conf.json` | `tureen.json` |
| --- | --- |
| `identifier`, `productName`, `version` | `app.id`, `app.name`, `app.version` |
| `build.frontendDist` | `frontend.dist` |
| Vite config and `package.json` at the root | `frontend.root` `.` and `frontend.devServer` `vite`: `tureen dev` starts Vite |
| `build.devUrl` without Vite | `frontend.devUrl`; start the dev server yourself |
| `build.beforeBuildCommand` (one line) | `frontend.buildCommand`, followed by `node tureen-shim/postbuild.mjs <dist>`; `cmd.exe` steps such as `taskkill ... 2>nul &` are dropped with a `partial` row |
| `app.windows[]` `label`, `title`, `width`, `height` | Same keys |
| `app.windows[].url` | `/` for `index.html` or no URL; `/<route>/` for routes ([window routes](#window-routes)) |
| `app.windows[].visible: false` | `visible: false`, except on the first window ([hidden windows](#hidden-windows)) |
| `app.windows[]` `minWidth`, `minHeight`, `center`, `backgroundColor`, `titleBarStyle`, `hiddenTitle`, `theme`, `preventOverflow`, `trafficLightPosition` | Same keys; Tauri's capitalized values are lowercased before mapping: `Overlay` becomes `overlay`, `Hidden` becomes `hidden`, `Visible` becomes `visible`, `Dark` becomes `dark`, `Light` becomes `light`; `Transparent` becomes `hidden`; `trafficLightPosition` is copied as `{ "x", "y" }` (macOS) ([window chrome](#window-chrome)) |
| Other window options | `not-implemented` rows: no equivalent option |
| `app.security.csp` string | `security.csp` ([inline scripts](#inline-scripts-and-csp)) |
| `app.security.csp` null | Tureen default CSP |
| `app.security.assetProtocol` | Built in: `assetUrl` and `convertFileSrc` serve local files with `fs:read` ([local files](#local-files-and-convertfilesrc)); the Tauri scope object is not copied |
| `plugins.deep-link.desktop.schemes` | `modules.deeplink.schemes` |
| `plugins.updater` | Manual: `modules.updater.endpoint` and `pubkeys` |
| `app.withGlobalTauri` | Manual: import from `@tauri-apps/*` instead of `window.__TAURI__` |
| `capabilities/*.json` and inline capabilities | `capabilities[]` ([capabilities](#capabilities)) |
| `tauri.<platform>.conf.json` | Manual review; overlays are not merged, except `tauri.sidecar.conf.json` whose bundle fields are merged ([bundled binaries](#bundled-binaries-and-resources)) |
| `bundle.externalBin` | `bundle.externalBin`, project-relative; `<name>-<target-triple>` variants are resolved when the declared path is absent ([bundled binaries](#bundled-binaries-and-resources)) |
| `bundle.resources` | `bundle.resources`; files and directories keep their relative paths; globs and target remaps are `manual` |
| `bundle.icon` | `bundle.icon`: the first `.icns` entry; other formats are listed |
| `bundle.copyright` | Same key |
| `bundle.macOS.minimumSystemVersion`, `bundle.macOS.category` | `bundle.macos.minimumSystemVersion` and `bundle.macos.category` |
| `bundle.targets`, `bundle.macOS.dmg` | Manual: `tureen build --format app` or `dmg`; layout and installer settings are not copied |

### Bundled binaries and resources

Tureen sidecar plugins (`plugins` in `tureen.json`, ADR 0017) are the
replacement for Tauri's Rust plugins that need native code: the sidecar
package has its own `tureen-plugin.json`, ops file, prebuilt binaries and
`tureen plugin lock` / `generate` flow; see
[native extensions](native-extensions.md). Tauri's `bundle.externalBin`
remains the way to ship a program used through `modules.process.commands`
or launched by the app, not a typed plugin operation.

Tauri resolves `bundle.externalBin` and `bundle.resources` against
`tauri.conf.json` (`src-tauri/` in a v2 project); Tureen resolves them against
the project root, so `--write` rebases every path. Tauri appends
`<target-triple>` to an external binary (`binaries/ffmpeg` becomes
`binaries/ffmpeg-aarch64-apple-darwin`). When the declared path does not
exist, `--write` copies every matching `<path>-<triple>` file instead and
reports a `partial` row. Tureen stages each file with its basename
(`Contents/MacOS/ffmpeg-aarch64-apple-darwin` on macOS), so remove the
variants that the app does not ship and list the staged basenames in the
process `program` candidates. A declared path that exists is copied as is.

When `src-tauri/tauri.sidecar.conf.json` exists, `--write` reads it and
merges its `bundle` object into the config that drives `tauri_bundle`:
`externalBin` and `resources` concatenate without duplicates, a bundle key
that `tauri.conf.json` does not set is copied, and a conflicting value keeps
the `tauri.conf.json` value with a `partial` row. Other top-level keys of the
sidecar file (for example `app` or `build` overrides) are not applied; the
report names them as not merged. Tureen treats the sidecar file as a bundle
overlay; if the Tauri build passes it with `--config`, migration folds its
bundle fields into `tureen.json`.

Every basename in the merged `bundle.externalBin`, after removing a
`-<target-triple>` suffix, and every literal `resolve_tool("ENV", "name")`
in `src-tauri/src/binaries.rs` also becomes a `modules.process.commands`
entry. The command sets `allowOverride: true` and `args: []` and lists the
staged `$EXEDIR/<basename>` files first, then `$EXEDIR/<name>`,
`$EXEDIR/binaries/<name>`, `$RESOURCE/<name>`, `$RESOURCE/binaries/<name>`,
`/opt/homebrew/bin/<name>`, `/usr/local/bin/<name>`, `/usr/bin/<name>` and
the bare `<name>` PATH fallback. The report row is `partial`: Tureen stages
externalBin by basename, so use the exact candidates or stage the selected
target variant as the base name; review the arguments, environment and
working directory, and whether the app exposes a binary override. If an
`externalBin` file is missing, the row is `manual` and no command is
invented.

`bundle.resources` accepts files and directories and keeps the
project-relative path under `Contents/Resources` on macOS (the app root
elsewhere). Tauri globs and resource target remaps are `manual`: list each
file and keep its source path. The macOS metadata maps one to one; the first
`.icns` of `bundle.icon` becomes `bundle.icon` and other icon formats are
listed. `bundle.macOS.dmg`, signing settings and `bundle.targets` are
`manual`: use `tureen build --format app` or `dmg` and the signing flags.
`tureen build` refuses a missing path or a symbolic link that leaves the
project, and `tureen doctor` lists missing paths.

### Sidecars and custom URI schemes

`Command::new_sidecar("name")` becomes an entry in `bundle.externalBin` plus a
skeleton command in `modules.process.commands`:

```json
"process": { "commands": { "video-tools": {
  "program": ["$EXEDIR/video-tools-aarch64-apple-darwin", "$EXEDIR/video-tools-x86_64-apple-darwin", "video-tools"],
  "args": []
} } }
```

The report row is `partial`: add the arguments the sidecar needs (as literals,
groups or typed values), add its environment and working directory, then call
`process.run` or `process.spawn` with the command name. The candidates try the
staged basenames first and the bare name in `PATH` last, so `tureen dev` can
use an installed tool. A dynamic sidecar name is `manual`: list the file in
`bundle.externalBin` and declare the command by hand. The Tauri
`Command.sidecar("name")` call in the page still rejects with `E_UNSUPPORTED`;
replace it with `Command.create("video-tools", args)` so that it calls the
declared command.

A tool bundled through `tauri.sidecar.conf.json` and resolved by hand in
`src-tauri/src/binaries.rs` gets the same skeleton even without
`Command::new_sidecar`. For example, `binaries/ffmpeg` plus
`resolve_tool("TUREEN_FFMPEG", "ffmpeg")` declares `ffmpeg` with
`"allowOverride": true`, `"args": []` and the staged `$EXEDIR` files first,
then the fixed candidates and the PATH fallback
([bundled binaries](#bundled-binaries-and-resources)).

`register_uri_scheme_protocol` and
`register_asynchronous_uri_scheme_protocol` map to the
[local-file asset protocol](#local-files-and-convertfilesrc) when the handler
reads local files (`std::fs`, `tokio::fs`, `File`): replace the URL with
`assetUrl(path)` (or `convertFileSrc`). The route serves `GET` and `HEAD` with
Range and an `fs:read` check. The Tauri scheme name is not registered, so
review the URL shape, headers and MIME. A handler that returns something else
is `manual`: keep it in a custom host, or serve its local files with
`assetUrl`.

`app.emit` keeps the event mapping: the page calls `event.emit` through the
`@tauri-apps/api/event` shim. An emit from Rust is `manual`: `rt.emit` in a
custom host, or `event.emit` from the page. Tureen has no app-specific emit
operation.

### Local files and convertFileSrc

The asset protocol is built in. `assetUrl(path)` (exported by
`@tureen/api`) and the Tauri `convertFileSrc` shim return
`tureen://app/__tureen/file?path=...` (or the loopback dev asset origin when
`tureen dev` provides one). The runtime resolves the path, checks `fs:read`
for the calling window, and serves `GET` and `HEAD` with Range and the
correct MIME. `loadFileSrc` is an alias inside a Tureen window and keeps the
blob fallback elsewhere. `app.security.assetProtocol` is not copied: grant
`fs:read` scopes instead.

### Window routes

The Tureen asset server serves files. It adds `index.html` only to paths that
end with `/`, and it has no single-page-app fallback: reloading `/settings`
returns 404 unless a file exists there. A window URL without a file extension
becomes `/<route>/`, and the build command runs
`postbuild.mjs --route /<route>/`, which copies `index.html` (or
`<route>.html`) to `<dist>/<route>/index.html`. The report flags client-side
routers found in `package.json`. Use hash history, or add a `--route` for
every route a user can reload. In `tureen dev`, Vite serves all routes.

### Hidden windows

`tureen.json` windows accept `visible` (default `true`), and the `window`
module has `window.show` and `window.hide` (permission `window:modify`,
scoped by label like the other window operations). A hidden window is open:
its page loads and runs, and hiding it keeps its page state. `window.focus`
also shows a window. `window.getInfo` and `window.list` report `visible`.

A Tauri app often declares its secondary windows with `visible: false` and
shows them from a command. `--write` copies such a window to `tureen.json`
with `visible: false`, and the window shim maps the Tauri calls:

- `show()` calls `window.show`, `hide()` calls `window.hide`;
- `isVisible()` returns `visible` from `window.getInfo`;
- `WebviewWindow.getByLabel(label)` returns the window, which is open
  whether it is visible or not;
- `new WebviewWindow(label, { visible: false })` opens a hidden window with
  `window.create`.

Grant `window:modify` with a window scope that lists the label to the
capability of the window that calls `show()` or `hide()`. Commands that
showed a window from Rust (`app.get_webview_window("settings").show()`)
become `WebviewWindow.getByLabel("settings").show()` in `commands.ts`.

The first window is an exception: Tauri apps often show it from Rust setup
code, which is not ported, so `--write` keeps it visible and reports a
`partial` row. If the page shows the first window itself, set
`"visible": false` on it in `tureen.json` and grant `window:modify` for its
label.

### Window chrome

`--write` copies `minWidth`, `minHeight`, `center`, `backgroundColor`,
`titleBarStyle`, `hiddenTitle`, `theme`, `preventOverflow` and
`trafficLightPosition` to the window entry. Tauri's capitalized values are
lowercased first: `Overlay`, `Hidden`
and `Visible` become `overlay`, `hidden` and `visible`; `Dark` and `Light`
become `dark` and `light`; `Transparent` goes through the transparent mapping
below. Tauri's deprecated `titleBarStyle: "transparent"` becomes `"hidden"`
with a `partial` row; `overlay` is copied as is and `hiddenTitle` often
accompanies it. Tureen centers by default while Tauri does not, so a Tauri
window without `center` is still reported as a difference; set
`"center": false` when the app placed its window itself.
`trafficLightPosition` must be an object with integer `x` and `y` from 0 to
1024; an invalid value is reported as a `manual` row and not copied. Other
platforms ignore it. On macOS x moves the traffic-light group and y sets the
title-bar container height to `close.height + y`; the buttons keep their
native y in that container, so their visible offset from the window top
grows with y — the same position Tauri renders for the value.

The chrome maps fully on macOS. GTK and Windows open the window but return
`E_UNSUPPORTED` from `window.create` for `hidden`/`overlay` title bars,
`hiddenTitle` and non-system themes; a manifest window with those fields
fails to open on those platforms. Set the fields only for a macOS build, or
deliver a platform-specific `tureen.json`. GTK approximates a requested
`theme` with the global dark preference; Windows has no per-window theme.

`--write` detects `tauri-plugin-window-state` from the Cargo.toml
dependency, `plugins.window-state` or a `window-state:` capability, and sets
`"state": true` on the migrated windows. The plugin row is `mapped`. The
runtime then stores `x`, `y`, `width`, `height` and `maximized` per label in
`$APPDATA/window-state.json`, restores it before the first show, clamps
off-screen positions and saves after a debounced move, on close and on quit.
`center` applies only when no usable saved geometry exists. The shim's
`restoreStateCurrent()` and `saveWindowState()` keep using `localStorage`;
with `state: true` the runtime has already restored the window, so do not
call both.

### Custom title bars and dragging

Tauri custom title bars usually carry `data-tauri-drag-region`. The Tureen
page bridge binds `mousedown` on that attribute (primary button) to
`window.startDragging`; buttons, links, inputs and other interactive controls
inside the region keep their own behavior. WKWebView reports no support for
`-webkit-app-region: drag` in the tested build (**VERIFIED** with
`CSS.supports`), so use the data attribute or call
`Window.startDragging()` from your own `mousedown` handler instead of relying
on the CSS property.

`Window.startDragging()` maps to `window.startDragging` (`window:modify`,
window scope; the target defaults to the calling window). Call it during a
mouse-down. macOS needs the current mouse event and returns `E_UNSUPPORTED`
outside one; GTK and Windows return `E_UNSUPPORTED` when no primary button is
held. The pointer does not have to be on the native title bar. A zoomed
(maximized) macOS window restores its normal size before the drag, and
`preventOverflow` does not clamp the frame while the window server moves it,
so the drag follows the pointer instead of snapping back to the zoomed frame.
Because AppKit returns from the drag call immediately and may not send a
mouseUp, the runtime polls the pressed button and ends the drag state on
release. The macOS error path, the zoomed-drag state and the missing CSS
support are **VERIFIED**; a real native drag gesture is **UNVERIFIED**
because the tests cannot synthesize a trusted mouse-down. GTK and Windows
are **UNVERIFIED** in this phase
([window dragging](../../specs/core/API_DESIGN.md#window-dragging-p5b)).

### Close requests

`Window.onCloseRequested(handler)` works: the first listener enables the
runtime close guard (`window.setCloseGuard`), the event arrives as
`tauri://close-requested` with `preventDefault()`, and the shim force-closes
the window unless the handler prevents it. `destroy()` force-closes;
`close()` asks the guard. Grant `window:close` with a window scope that
lists the label. Unlisten: call the returned function; the last listener
disables the guard. Only the current window can register the listener,
because Tureen events are page-local.

The same gate covers the native close button, Cmd+W and app quit. A quit
that a guarded window refuses is cancelled; force the close first if the
app should exit after saving. There is no timeout: a handler that never
answers keeps the window open, and the OS force-quit still works. The shim
maps Tauri's `CloseRequestedEvent`; a Rust-side `WindowEvent::CloseRequested`
handler must move to the page or to a custom host.

In `tureen dev` with a dev server (`frontend.devServer` `vite` or
`frontend.devUrl`), every window loads its page from the dev server: the
windows of `tureen.json` and the windows that `window.create` opens. Mobile
runtimes have one full-screen window: they ignore `visible`, and
`window.show` and `window.hide` return `E_UNSUPPORTED`.

### Menus, roles and Open Recent

`PredefinedMenuItem` emits a native `role` instead of a page-side action:
`About`, `Services`, `Hide`, `HideOthers`, `ShowAll`, `Quit`,
`CloseWindow`, `Minimize`, `Maximize` (the macOS zoom), `Fullscreen`,
`Undo`, `Redo`, `Cut`, `Copy`, `Paste`, `SelectAll` and `Separator`. On
macOS the roles use the AppKit selectors and key equivalents, so Copy and
Paste work in the focused text field; the old `document.execCommand` shim is
gone. Quit and Close still go through the close guard and quit gate.
`Menu.setAsAppMenu()` sends one top-level `app` role menu. The runtime merges
the menu's custom items (Settings, About, ...) with the standard About,
Services, hide/show, Close and Quit items and never adds a second
application menu.

After `Menu.setAsWindowMenu()` or `setAsAppMenu()`, item changes are live:
`MenuItem.setText/setEnabled/setAccelerator` and
`CheckMenuItem.setChecked` call `menu.setItem`, while a submenu label or
enabled change re-sets the menu; `append`, `prepend`, `insert`,
`remove` and `removeAt` on a submenu call `menu.setSubmenuItems`, which is
how an Open Recent list updates without rebuilding the whole menu bar. A
role item has no id, so the shim re-sets the menu to change its label or
enabled state. Calls made before the menu is set, or on an item that the
runtime no longer knows, warn once and do not fail the app.

Only custom items emit `menu.click`, delivered with their id. The shim
subscribes once and dispatches the event to the item's `action` callback.
A Tauri app that handled menu events in Rust through `on_menu_event` or its
own `menu-action` bridge must port that handler to the page: either pass an
`action` function when creating the item or subscribe with
`menu.onClick` from `@tureen/api` and route on the id. Role items never
reach that handler. Context menus (`popup`) keep the same routing.

macOS maps every role. GTK maps About, Quit, Close, Minimize, Zoom,
Fullscreen and the editing roles, and shows Services, Hide, HideOthers and
ShowAll disabled. Windows maps Quit, Close, Minimize and Zoom and shows the
other roles disabled. Neither platform runs a different command for a role
it cannot provide, and neither dispatches an application menu (the window
menu bar is used).

### Inline scripts and CSP

Tauri adds hashes of inline scripts to the CSP at build time. Tureen does
not; its default CSP has `script-src 'self'`. `postbuild.mjs` moves the body of
every inline `<script>` without `src` in the built pages to
`tureen-inline-<hash>.js` next to the page. This covers the bootstrap script
of SvelteKit's static adapter. When Tauri's CSP is null, add the
`connect-src` or `img-src` sources that the app needs to `security.csp`. The
report lists inline scripts of source HTML files with their line.

## Vite aliases

`withTureenShim(config)` accepts a config object, a promise or a function. It
prepends the shim aliases to `resolve.alias` and excludes `@tauri-apps/api`
from dependency pre-bundling. `--write` patches `vite.config.{ts,mts,js,mjs}`
only when it has exactly one `export default` as its last statement;
otherwise the report says why and you wrap the config by hand:

```ts
import { withTureenShim } from "./tureen-shim/vite.mjs";
export default withTureenShim(defineConfig({ /* ... */ }));
```

Without a Vite config, `--write` rewrites safe `@tauri-apps/api/core`
`invoke` imports to `@tureen/api` and the
[import rewriting](#import-rewriting) cases. Point other bundlers at
`tureen-shim/*.ts` with the list in `vite.mjs`.

### Import rewriting

Without an alias, only leading, semicolon-terminated static imports of named
bindings are candidates, and only when every name in the declaration has a
mapping:

| Module | Names |
| --- | --- |
| `@tauri-apps/api/event` | `listen`, `emit` |
| `@tauri-apps/api/path` | `appDataDir`, `appConfigDir`, `appCacheDir`, `appLogDir`, `homeDir`, `tempDir`, `resourceDir`, `documentDir`, `downloadDir` |
| `@tauri-apps/api/app` | `getName`, `getVersion` |
| `@tauri-apps/plugin-clipboard-manager` | `readText`, `writeText` |
| `@tauri-apps/plugin-opener` | `openUrl` |
| `@tauri-apps/plugin-process` | `exit` |
| `@tauri-apps/plugin-dialog` | `message`, `ask`, `confirm` |
| `@tauri-apps/plugin-notification` | `sendNotification` |
| `@tauri-apps/plugin-log` | `trace`, `debug`, `info`, `warn`, `error` |

## Frontend imports

Each imported name gets the status of its shim. The status of every export
is declared in the `// @map` header of its file in
[`cli/shims/tauri/src`](../../cli/shims/tauri/src/core.ts); the
[skill mapping](../../skills/tureen-port-from-tauri/references/mapping.md)
lists them per module. A name that a shim does not export is `manual`.
Highlights:

| Module | Behavior |
| --- | --- |
| `core` | `invoke` dispatches to `tureen-shim/commands.ts`; `plugin:*` commands reject; `convertFileSrc` returns `assetUrl(path)` and `loadFileSrc` is an alias |
| `event` | `listen`, `once`, `emit`; `/` in names becomes `.` |
| `window`, `webviewWindow` | Title, size, focus, close, destroy, onCloseRequested, fullscreen, info, chrome, startDragging and drag-drop phases; other controls warn once and do nothing |
| `path` | Directories, `join`, `resolve`, `BaseDirectory` |
| `menu`, `tray` | Classes over `menu.setWindowMenu`, `menu.setItem`, `menu.setSubmenuItems`, `menu.popup` and `tray.set`; predefined items are native roles, and item/submenu mutations update the set menu |
| `plugin-fs` | Calls with `baseDir`, file handles and `watch` over the fs module |
| `plugin-store` | `Store`, `LazyStore`, `load`; the store name is the file name without extension |
| `plugin-http` | `fetch` returns a `Response` over `http.fetch` |
| `plugin-shell` | `Command` over declared process commands; `Command.sidecar` rejects, so use the command name that migration declares |

A call to a `not-implemented` export rejects with `E_UNSUPPORTED` and a
message that links to [not implemented](#not-implemented); a `partial`
no-op warns once in the console.

## Invoke calls

A literal `invoke("name")` of a command found in Rust is `mapped`: the shim
calls the `name` entry of `tureen-shim/commands.ts`. An `invoke` of an
unknown command, of a non-literal name or of a `plugin:*` command is
`manual`.

## Commands

`tureen-shim/commands.ts` has an `<Name>Args` interface per command, typed
from the Rust parameters, including `serde` structs and enums
(`rename_all`, `rename`, `skip`, `default`, `flatten`), and a comment with
the Rust signature and its location. Replace each `notPorted(...)` with the
body ported to TypeScript over the SDK modules. With `--stubs`, the commands
call native operations instead ([stubs](#port-report-and-operation-stubs)).
Injected parameters (`State`, `AppHandle`, `Window`) are not part of the
arguments. A call of an entry that still calls `notPorted` rejects with
`E_UNSUPPORTED` and a link to this section. Types declared in two modules
are told apart by the module path of the reference (`crate::sampling::Snapshot`)
or, without a path, by the file of the command. `chrono` and `time` dates
are strings.

Each page has its own copy of `commands.ts`. State kept in a module
variable is not shared between windows; use `localStorage`, the store
module or events.

## Events

Page listeners need no permission; `emit` needs `event:emit`. Event names
allow `[A-Za-z0-9_.:-]`: the shim replaces `/` with `.`, so a native emitter
must use the renamed name. Events emitted or listened to in Rust are
`manual`: emit them from a custom host with `rt.emit`, or from the page.

## Plugins

| Tauri plugin | Status | Tureen |
| --- | --- | --- |
| clipboard-manager | partial | `clipboard`: text, HTML, PNG on Linux, macOS and Windows; clear is not implemented |
| deep-link | partial | `deeplink` and `modules.deeplink.schemes`; run-time registration is not implemented |
| dialog | partial | `dialog`; chosen paths become fs grants for the session (a save pick grants read and write); the Tureen `dialog.open`/`save` operations accept `persist: true` |
| fs | partial | `fs` with scopes; no streams |
| http | partial | `http.fetch` with an URL scope; no streaming; Linux, macOS and Windows |
| log | mapped | `log.write` |
| notification | partial | `notification.show` on Linux, macOS and Windows; actions and channels are not implemented |
| opener | partial | `shell.open` for URLs and existing files/folders in `fs:read`, and `shell.reveal`; `openWith` is ignored because Tureen never launches a program |
| os | partial | `os.info`, `os.supports` and `os.accentColor`; hostname is not implemented |
| persisted-scope | partial | `dialog.open`/`save` with `persist: true` and `dragdrop.enable` with `grant: "persistent"` keep grants; list and revoke them with `dialog.listGrants` and `dialog.revokeGrant`. Automatic persistence of every fs scope change is not reproduced |
| process | partial | `app.exit`; relaunch is not implemented |
| shell | partial | `process.run`/`spawn` with declared commands on Linux and macOS; `bundle.externalBin` plus `modules.process.commands` cover sidecars; `shell.open` for URLs |
| single-instance | partial | `modules.deeplink.singleInstance` forwards deep links on Linux; macOS and Windows are not implemented |
| store | mapped | `store` |
| updater | partial | `updater` with signed manifests on Linux and macOS, and on Windows with a runtime that links OpenSSL |
| websocket | partial | Browser `WebSocket`; allow the server in `connect-src` |
| window-state | mapped | `window`: migration sets `"state": true` when the plugin is detected; `saveWindowState`/`restoreStateCurrent` keep using `localStorage`, so do not call both |
| global-shortcut | not implemented | The shim sees keys only while the window has focus |
| autostart, positioner, sql, stronghold, upload, barcode-scanner, biometric, geolocation, haptics, nfc, cli | not implemented | No module |
| localhost | n.a. | Assets are served without a listener |

Tauri delivers file drops to the page without a permission. Tureen needs
`dragdrop:receive`; without it the shim warns once and no drop arrives.
`Window.onDragDropEvent` maps `enter`, `over`, `drop` and `leave` with
`paths` and a physical `position`. Enter, over and leave never grant
access; only a drop can add a session or persisted `fs:read` grant.

Tauri apps and libraries detect the host through
`window.__TAURI_INTERNALS__`. Under Tureen the page bridge defines a
minimal object with the current window/webview labels, `transformCallback`
and a rejecting `invoke`; `window.__TAURI__` stays undefined. A bundled
`@tauri-apps/api` that calls the internals directly fails with
`E_UNSUPPORTED` instead of a `TypeError`; app commands still go through
the Tureen shim.

## Capabilities

Each Tauri capability becomes a Tureen capability with the same identifier,
window labels and platforms (lowercase). `allow-*` permissions map to Tureen
permissions; window permissions get a window scope with the labels of the
capability. `deny-*` permissions go to `deny` with the whole Tureen
permission, which is coarser than the Tauri command and never weaker. Fs path
scopes keep their variables when Tureen has an equivalent. A capability with
remote origins, webview selectors or unknown keys is skipped. A deny that
cannot be translated, a linked capability file or a window with a remote page
withholds **all** grants. Permissions without an equivalent are dropped;
dropping an allow cannot widen access. Event and store scopes are not
generated: without rules, any event or store name is allowed.

## Native Rust

`manage`, `setup`, window events and background tasks are `manual`: keep the
state in TypeScript, or port them to a custom host. Calls of `std::fs`,
`reqwest` and `Command::new` map to the fs, http and process modules.
`Command::new_sidecar` becomes `bundle.externalBin` plus a process command
([sidecars](#sidecars-and-custom-uri-schemes)), and a local-file URI scheme
handler maps to the asset protocol. Other custom URI schemes,
`rusqlite`/`sqlx` and `keyring` are not implemented.
See [Rust to C++](../../skills/tureen-port-from-tauri/references/rust-to-cpp.md).

## Not implemented

A `not-implemented` row names a Tauri feature with no Tureen equivalent and
suggests an issue title. The shim export rejects with `E_UNSUPPORTED`, or
does nothing and warns once. Remove the call, port it to a native operation
in a custom host, or open the suggested issue. `--check` lists these rows
without failing on them.

## Port report and operation stubs

```sh
tureen migrate --from tauri ./notes --report --json
tureen migrate --from tauri ./notes --stubs --module notes
tureen migrate --from tauri ./notes --stubs --module notes --write
```

`--report` is read-only and cannot be combined with `--write` or
`--stubs`. It returns the sections `commands`, `invokes`, `events`,
`plugins`, `capabilities`, `frontend`, `native` and `project`
(configuration, inline scripts, routers, stores), with a `summary` count per
status. `gaps` repeats the `not-implemented` rows with their suggested
issue; `suggested` lists the Tureen permissions and scopes that correspond to
the capability files. Without `--json` the same report is printed as text.
A file the scanner cannot read becomes a `manual` row instead of stopping
the report.

`--stubs` adds three files under `tureen-port/` to the preview, or writes
them with `--write`:

| File | Contents |
| --- | --- |
| `ops/<module>.json` | One operation definition per `#[tauri::command]`, in the format of `runtime/ops` |
| `native/<module>_ops.cpp` | `register_ops(tureen::Runtime &)` with one handler per command. Each reads its arguments and fails with `E_UNSUPPORTED` until its TODO is ported. |
| `src/<module>.ts` | Typed functions that call the operations |

Operation names are `<module>.<camelCaseName>`. The module defaults to the
Cargo package name reduced to lowercase letters and digits, or `backend`;
`--module` must match `[a-z][a-z0-9]{0,31}` and must not name a built-in
module. Parameter and result schemas come from the Rust types, including
`serde` structs and enums declared in `src-tauri/src`. With `--stubs`,
`tureen-shim/commands.ts` maps each command to its operation and, without a
Vite alias, literal `invoke("<command>")` calls are renamed in files that the
lexer can rewrite safely. The command refuses to write if `tureen-port`
exists.

The generated C++ handlers target an in-process C ABI host; the prebuilt
runtime cannot load them
([ADR 0011](../../specs/decisions/0011-plugin-c-abi-v1.md)). Port commands to
TypeScript over the SDK modules, to a declared process command, or package
the native code as a sidecar extension: the ops JSON shape is the plugin ops
format (`tier: "plugin"`, module prefix and permissions), and
[`tureen plugin lock` and `tureen plugin generate`](native-extensions.md)
produce the lockfile pins and TypeScript bindings. The runtime never runs
generated stubs itself, so the generated handlers only run in a custom host
built from the runtime sources, with the definitions copied to `runtime/ops`
and regenerated. In `tureen dev` and `tureen test`, mock the operations with
`app.mock`.

The Rust scan is lexical. Commands generated by macros, Rust outside
`src-tauri/src` and TOML capability files are reported for manual review.
**VERIFIED** on the synthetic fixtures in `runtime/tests/cli/migration` by
`runtime/tests/cli/migrate.py` and `runtime/tests/cli/migrate_port.py`, which
also check the generated definitions with `tureen-opgen` and compile the
generated C++.

## Check a port

`tureen migrate --from tauri <dir> --check` is read-only. It exits 0 only
when nothing is pending:

- `tureen.json` exists and is valid;
- `tureen-shim/` is complete; files that differ from this CLI's shims are
  listed;
- no entry of `tureen-shim/commands.ts` still calls `notPorted`;
- the Vite config uses `withTureenShim`, or, without Vite, no
  `@tauri-apps/*` import is left;
- `frontend.buildCommand` runs `postbuild.mjs`;
- no frontend import, `invoke`, event or project row is `manual`.

`not-implemented` calls are listed but do not fail the check. With `--json`
the result is `{ ok, pending[], notImplemented[] }`; each pending item has a
file, a line, an action and a link.

## Coverage on real apps

`benchmarks/real-apps/migrate_coverage.py` fetches each app of
`benchmarks/real-apps/migrate-corpus.json` at its pinned commit and runs
`tureen migrate --from tauri <app> --report --json`. Items are the report
rows; `n.a.` rows are excluded. "Mapped" counts `mapped` rows; "covered"
counts `mapped` and `partial` rows. "Before" is the CLI at commit
`88590aa`; "after" is this version, which also finds
more items (window options, inline scripts, routers, project settings), so
the denominators differ. **VERIFIED** on the pinned commits on Linux,
2026-12-11. The percentages measure the analysis, not a working port.

| App (license) | Items before | Mapped before | Covered before | Items after | Mapped after | Covered after |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [Pomotroid](https://github.com/Splode/pomotroid) (MIT) | 128 | 35.2% | 55.5% | 166 | 42.2% | 60.8% |
| [Floral Notepaper](https://github.com/Achilng/floral-notepaper) (MIT) | 312 | 25.0% | 67.0% | 328 | 36.0% | 67.4% |
| [CC Switch](https://github.com/farion1231/cc-switch) (MIT) | 2157 | 19.1% | 73.9% | 2181 | 21.2% | 74.3% |
| [NeoHtop](https://github.com/Abdenasser/neohtop) (MIT) | 104 | 16.3% | 60.6% | 175 | 34.3% | 59.4% |
| [EcoPaste](https://github.com/ayangweb/EcoPaste) (Apache-2.0) | 278 | 4.3% | 35.3% | 298 | 8.1% | 37.9% |
| [HuLa](https://github.com/HuLaSpark/HuLa) (Apache-2.0) | failed | | | 937 | 46.9% | 72.8% |

The previous CLI stopped on HuLa with "source token limit exceeded"; this
version reports the file as a `manual` row. Most remaining `manual` rows are
command bodies and Rust code (state, emits, plugin calls inside commands).
Most `not-implemented` rows are window options, global shortcuts, SQL,
autostart and file associations.

## End-to-end on real apps

`benchmarks/real-apps/migrate-e2e.sh` checks that a project migrated with
this guide runs. For each app of `benchmarks/real-apps/migrate-e2e.json`, at
the commit pinned in `migrate-corpus.json`, it runs `tureen migrate --write`,
copies the hand-ported commands of `benchmarks/real-apps/migrate-e2e/<app>/`
into `tureen-shim/`, installs the dependencies, runs
`frontend.buildCommand`, starts `tureen dev --detach` under Xvfb, waits for
the first page in the accessibility tree, clicks through it, fails on any
console error and runs `--check`. Evidence (steps, snapshots, screenshots,
logs, the generated files) goes to `out/migrate-e2e/<app>/`. Run it only on
a disposable Debian or Ubuntu builder:

```sh
bash benchmarks/real-apps/migrate-e2e.sh [app ...]
```

The commands were ported following only this guide and the
[skill](../../skills/tureen-port-from-tauri/SKILL.md): TypeScript over the SDK
and the shims, the smallest set that the first page and the clicks need.
**VERIFIED** on Linux (Debian 13, WebKitGTK 2.54, node 22.24), 2026-12-11:

| App | First page | Interaction | Commands ported | Still `notPorted` |
| --- | --- | --- | ---: | ---: |
| Pomotroid | Timer dial, no console error | Play counts down, Pause, Reset back to 25:00 | 5 of 25 | 20 |
| NeoHtop | Process view shell, no console error; the table is empty | The menu opens; Settings shows the hidden `settings` window, loaded from the Vite server, on its General pane | 3 of 18 | 15 |
| Floral Notepaper | Editor and note list, no console error | New note is written under `$APPDATA` with the fs module and listed | 8 of 45 | 37 |

![Pomotroid on Tureen after Play](images/migrate-e2e-pomotroid.png)
![NeoHtop on Tureen with its menu open](images/migrate-e2e-neohtop.png)
![The NeoHtop settings window on Tureen in tureen dev](images/migrate-e2e-neohtop-settings.png)

What these runs do not show:

- **not implemented**: NeoHtop samples processes in Rust (`get_processes`);
  the page shows "port the Rust command" in a banner. It needs a native
  operation (`--stubs`) or a declared `ps` command.
- The NeoHtop settings window shows an error banner for
  `read_preferences`, which is not ported. The click checks that the window
  is visible (`document.visibilityState`) and that its page comes from the
  Vite server (`location.origin`).
- Floral Notepaper shows a toast for `take_startup_file` after the new
  note; categories, images, settings and the updater are not ported. Its
  `convertFileSrc` calls were `not-implemented` rows in that run; the
  current CLI maps them to `assetUrl`.
- **UNVERIFIED**: packaged builds (`tureen build`), Windows and macOS, and
  every screen not listed above.

The runs found and fixed these problems in the runtime, the CLI and the
shims: hidden windows opened at start (now `visible: false` and
`window.show`), `window.create` loading pages from `tureen://app` instead
of the dev server in `tureen dev`, a Windows-only `beforeBuildCommand`
(`taskkill ... 2>nul &`) that broke the build, a result type with the same
name in two Rust modules typed as `Record<string, unknown>`, `chrono` dates
typed as objects, and errors that linked to the wrong section. They also
added two pitfalls to the skill: the app data directory must be in the
`fs:write` scope (`$APPDATA`, not only `$APPDATA/**`) for the first
`mkdir`; and the NeoHtop menu (bits-ui) did not open on `tureen act click`
but opened on `tureen act press --key Enter`.

## Agent skill

The repository includes an [Agent Skill](../../skills/tureen-port-from-tauri/SKILL.md)
that guides a coding agent through a port: inventory, configuration,
commands, events, plugins, the test loop and the final checks. Its
references hold the [mapping tables](../../skills/tureen-port-from-tauri/references/mapping.md),
[Rust to C++ equivalents](../../skills/tureen-port-from-tauri/references/rust-to-cpp.md)
and [pitfalls](../../skills/tureen-port-from-tauri/references/pitfalls.md).

To install it, copy the `skills/tureen-port-from-tauri` directory into the
skills directory that your agent reads (see its documentation), for example:

```sh
mkdir -p <agent-skills-dir>
cp -R <tureen-checkout>/skills/tureen-port-from-tauri <agent-skills-dir>/
```

Agents that read the [Agent Skills](https://agentskills.io/specification)
format load it from its `name` and `description`. Other agents can be
pointed at `SKILL.md` directly. Then ask the agent to port the project, for
example "Port this Tauri app to Tureen". Links in the skill point to files in
a Tureen checkout; keep one available to the agent.

## Electron mappings

| Electron input | Tureen result |
| --- | --- |
| Package name, product name, version and valid `build.appId` | App metadata; a provisional ID if needed |
| Literal `BrowserWindow` options in the main entry | Windows with synthetic labels and static title, width and height |
| Preload `contextBridge.exposeInMainWorld` | File, line and exposed namespace for review |
| `ipcMain` and `ipcRenderer` calls | File, line and literal channel when available |
| Node main process, preload options, dynamic windows and native modules | No direct equivalent. Use SDK operations, a native plugin or an explicitly scoped sidecar |

No renderer permissions are inferred from Node access. Check each bridge
method, its callers and the native resources it needs before granting access.

## Inspection limits and follow-up

Source analysis is a lexical inventory, not a compiler or module resolver.
Computed properties, aliases, template interpolations, scripts in component
markup, generated code and custom loaders need manual inspection. Findings
can include unused code. The tool skips symbolic links, dependencies and
standard build-output directories; point it at source rather than a bundle.
An unreadable or oversized input stops the migration rather than silently
producing a truncated conversion.

Inspect the [capability model](../../specs/security/SECURITY_MODEL.md), verify
frontend assets and run the application on each target WebView. **UNVERIFIED:**
behavioral equivalence of arbitrary migrated projects. Static conversion is
not evidence that native code, permissions or rendering behave identically.
