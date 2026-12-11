# Tauri to Tureen mappings

Status as of Tureen 0.6.0. **VERIFIED** rows are implemented in
`runtime/ops/*.json`; check platforms there. "Not implemented" means
Tureen has no equivalent today: tell the user instead of emulating it.
`tureen migrate --report` applies the same tables to a project
(`cli/src/migrate_tauri.cpp`, `cli/src/migrate_source.cpp`).

## Frontend API

| Tauri | Tureen | Notes |
| --- | --- | --- |
| `invoke(cmd, args)` from `@tauri-apps/api/core` | `invoke(op, args, options)` from `@tureen/api` | Operation names have two segments: `module.camelCase`. `options.signal` cancels. Errors are `TureenError` with an `E_*` code. |
| `Channel` | Not implemented | Emit events (`rt.emit`) or return a stream id (`rt.open_stream`, page: `stream(id)`). |
| `convertFileSrc` | Not implemented | Read the file with `fs.readFile` and use a `Blob` URL. |
| `listen`, `once` from `@tauri-apps/api/event` | `listen(name, fn)` | Synchronous unlisten function; the handler receives the payload, not `{ event, id, payload }`. The migrator writes a local `listen` that keeps the Tauri shape. |
| `emit`, `emitTo` | `event.emit({ name, payload, target })` | Needs `event:emit` and an `event` scope with the names. Native receivers use `rt.on_event`. |
| `@tauri-apps/api/window`, `webviewWindow`, `webview` | `window.list/getInfo/create/close/setTitle/setSize/focus` | One WebView per window. Position, fullscreen, decorations, always-on-top and most other controls: not implemented. |
| `@tauri-apps/api/path` | `path.appDataDir`, `appConfigDir`, `appCacheDir`, `appLogDir`, `homeDir`, `tempDir`, `resourceDir`, `documentDir`, `downloadDir` | Asynchronous. No `join`, `resolve`, `basename`: use string helpers. Other directories: not implemented. |
| `@tauri-apps/api/app` `getName`, `getVersion` | `app.getInfo()` | Returns `id`, `name`, `version`, `runtimeVersion`. |
| `@tauri-apps/api/menu` | `menu.setWindowMenu({ items })`, `menu.popup({ items })`, event `menu.click` | Linux. Item arrays, not menu objects. |
| `@tauri-apps/api/tray` | `tray.set({ tooltip, items }, png)`, `tray.remove()`, events `tray.click`, `tray.menu` | Linux. |
| `@tauri-apps/api/image`, `dpi` | Not implemented | Sizes are plain integers. |
| `@tauri-apps/api/mocks` | `app.mock(op, result)` in `tureen test` | |

## Plugins

| Tauri plugin | Tureen | Status |
| --- | --- | --- |
| `clipboard-manager` | `clipboard.readText/writeText/readHtml/writeHtml/readImage/writeImage` | Partial: Linux only. |
| `deep-link` | `deeplink.getCurrent`, event `deeplink.open`, `modules.deeplink.schemes` | Partial: OS registration at install time is not implemented. |
| `dialog` | `dialog.open/save/message/confirm` | Partial: Linux only. `open` always returns an array. Picked paths become session grants for `fs`. |
| `fs` | `fs.readTextFile/readFile/writeTextFile/writeFile/stat/exists/readDir/mkdir/remove/rename/copyFile/watch/unwatch` | Partial: object parameters, absolute paths only (build them from `path.*Dir()`), no `baseDir`, no file handles or streams. |
| `http` | `http.fetch({ url, method, headers, body, responseType })` | Partial: Linux only. Returns `{ status, url, headers, body }`, not a `Response`. No streaming. |
| `log` | `log.write({ level, message, fields })` | Partial: levels `trace`..`error`; no configurable targets. |
| `notification` | `notification.show({ title, body })`, `permissionState()`, event `notification.click` | Partial: Linux only. |
| `opener` | `shell.open({ url })` | Partial: URLs allowed by the `shell` scope; opening paths and revealing files are not implemented. |
| `os` | `os.info()` | Partial: one asynchronous call returns `platform`, `arch`, `version`, `locale`. |
| `process` | `app.exit({ code })` | Partial: `relaunch` is not implemented. |
| `shell` | `process.run/spawn/write/kill`, event `process.output`/`process.exit` | Partial: Linux and macOS; only commands declared in `modules.process.commands`; no shell strings, no sidecars. |
| `single-instance` | `modules.deeplink.singleInstance` | Partial: forwards deep links on Linux; arbitrary arguments are not forwarded. |
| `store` | `store.get/set/delete/keys/clear({ key, value, store })` | Partial: named stores need the `store` scope; no `Store` class, no autosave option. |
| `updater` | `updater.check/install` | Partial: Linux; signed manifests with rollback. |
| `localhost` | Not needed | Assets are served from `tureen://app`. |
| `autostart`, `barcode-scanner`, `biometric`, `cli`, `geolocation`, `global-shortcut`, `haptics`, `nfc`, `persisted-scope`, `positioner`, `sql`, `stronghold`, `upload`, `websocket`, `window-state` | Not implemented | Use a declared process command or a native operation, or drop the feature. `websocket`: the WebView `WebSocket` API works if the CSP allows the URL. |

## Permissions

Tureen capabilities live in `tureen.json`:

```json
"capabilities": [{
  "id": "main",
  "windows": ["main"],
  "permissions": ["fs:read", "fs:write", "dialog:open"],
  "scopes": { "fs": { "allow": ["$APPDATA/**"], "deny": ["$APPDATA/secret"] } }
}]
```

| Tauri permission | Tureen |
| --- | --- |
| `core:default` | Nothing by default. Grant `app:read`, `path:read`, `window:read` only if the app calls them. `listen` needs no permission. |
| `core:event:allow-emit`, `allow-emit-to` | `event:emit` plus `scopes.event.allow: ["name", ...]` |
| `core:window:allow-close` / `allow-create` / `allow-set-title`, `allow-set-size`, `allow-set-focus` | `window:close` / `window:create` / `window:modify`, with a `window` scope of labels |
| `fs:allow-<dir>-read[-recursive]`, `-meta` | `fs:read` + `scopes.fs.allow: ["$DIR/*"]` (`"$DIR/**"` if recursive) |
| `fs:allow-<dir>-write[-recursive]` | `fs:write` + the same scope |
| `fs:allow-read-*`, `allow-exists`, `allow-stat` | `fs:read` |
| `fs:allow-write-*`, `allow-mkdir`, `allow-remove`, `allow-rename`, `allow-copy-file` | `fs:write` |
| `fs:scope` objects with `allow`/`deny` paths | `scopes.fs.allow` / `deny` |
| `dialog:allow-open` / `allow-save` / `allow-message`, `allow-ask`, `allow-confirm` | `dialog:open` / `dialog:save` / `dialog:message` |
| `clipboard-manager:allow-read-*` / `allow-write-*` | `clipboard:read` / `clipboard:write` (read also covers HTML and images) |
| `opener:allow-open-url` with URLs | `shell:open` + `scopes.shell.allow` |
| `shell:allow-execute` / `allow-spawn`, `allow-kill`, `allow-stdin-write` | `process:run` / `process:spawn` + `scopes.process.allow` (command names) |
| `http:default` with URLs | `http:fetch` + `scopes.http.allow` (required) |
| `notification:*` | `notification:show` |
| `store:*` | `store:read`, `store:write`; `scopes.store` for named stores |
| `os:*`, `log:*` | `os:read`, `log:write` |
| `process:allow-exit` | `app:exit` |
| `updater:allow-check` / `allow-download-and-install` | `updater:check` / `updater:install` |
| `deep-link:allow-get-current` | `deeplink:read` |
| App permissions (`<app>:allow-<command>`) | The `<module>:<command>` permission of the stub, only with a custom host and the definitions in `runtime/ops`. Otherwise none. |

Scope variables: `$APPDATA`, `$APPCONFIG`, `$APPCACHE`, `$APPLOG`, `$HOME`,
`$TEMP`, `$RESOURCE`, `$DOCUMENT`, `$DOWNLOAD`. Tauri directories without a
variable (`$APPLOCALDATA`, `$DESKTOP`, `$PICTURE`, ...) need an absolute
path or a design change.

## tauri.conf.json

| Tauri | `tureen.json` |
| --- | --- |
| `identifier`, `productName`, `version` | `app.id`, `app.name`, `app.version` |
| `app.windows[]` `label`, `title`, `width`, `height`, `url` | `windows[]` (local URLs only) |
| `app.security.csp` (string) | `security.csp` |
| `build.devUrl` (loopback) | `frontend.devUrl` |
| `build.frontendDist` | `frontend.dist` |
| `build.beforeBuildCommand` | `frontend.buildCommand` (review it) |
| `bundle.*` | `tureen build` targets; icons and signing differ. See [packaging](../../../docs/guides/packaging.md). |
| `plugins.*` | `modules.*` where a module has settings (`process`, `deeplink`, `updater`); otherwise none |
