# Tauri to Tureen mappings

Status as of Tureen 0.6.0. "Not implemented" means Tureen has no
equivalent today: tell the user instead of emulating it. `tureen migrate`
applies these tables to a project. The frontend tables below are the
`// @map` headers of the shims in `cli/shims/tauri/src`, which
`tureen migrate --write` copies to `tureen-shim/`. If they differ, the
headers are right. Statuses:

| Status | Meaning |
| --- | --- |
| `mapped` | Same call shape and behavior through the shim |
| `partial` | Works with the limits in the note; no-ops warn once in the console |
| `manual` | Needs a port decision |
| `not-implemented` | Rejects with `E_UNSUPPORTED`; no Tureen equivalent |

## Plugins

| Tauri plugin | Status | Tureen | Notes |
| --- | --- | --- | --- |
| `autostart` | not implemented | | No autostart module. |
| `barcode-scanner`, `biometric`, `geolocation`, `haptics`, `nfc` | not implemented | | Mobile plugins; no module. |
| `cli` | not implemented | | Parse arguments in a custom host. |
| `clipboard-manager` | partial | `clipboard` | Text, HTML and PNG; `clear` is not implemented; Linux, macOS and Windows. |
| `deep-link` | partial | `deeplink`, `modules.deeplink.schemes` | OS registration at run time is not implemented. |
| `dialog` | partial | `dialog` | Linux, macOS and Windows. Picked paths become session grants; the Tureen `dialog.open`/`save` operations accept `persist: true`. |
| `fs` | partial | `fs` | Shim keeps `baseDir`, file handles and `watch`; needs fs scopes; no streams. |
| `global-shortcut` | not implemented | | The shim sees keys only while the window has focus. |
| `http` | partial | `http` | Shim returns a `Response`; URL scope required; no streaming; Linux, macOS and Windows. |
| `localhost` | n.a. | | Assets are served from `tureen://app`. |
| `log` | mapped | `log` | No configurable targets. |
| `notification` | partial | `notification` | `notification.show` and `permissionState`; Linux, macOS and Windows. |
| `opener` | partial | `shell.open` | URLs, existing files and folders, and `shell.reveal`; `openWith` is ignored. |
| `os` | partial | `os` | `os.info`, `os.supports` and `os.accentColor`; `hostname` is not implemented. |
| `persisted-scope` | partial | dialog grants | The Tureen `dialog.open`/`save` accept `persist: true` and `dragdrop.enable` accepts `grant: "persistent"`; automatic persistence of every fs scope change is not reproduced. |
| `positioner` | not implemented | | No window positions. |
| `process` | partial | `app.exit` | `relaunch` is not implemented. |
| `shell` | partial | `process`, `shell.open` | Declared commands on Linux and macOS; `bundle.externalBin` and `modules.process.commands` cover sidecars; no shell strings. |
| `single-instance` | partial | `modules.deeplink.singleInstance` | Forwards deep links on Linux only. |
| `sql` | not implemented | | Use `store`, a process command or a native operation. |
| `store` | mapped | `store` | Store name: file name without extension; Tauri data is not imported. |
| `stronghold` | not implemented | | No secrets module. |
| `updater` | partial | `updater` | Signed manifests with rollback on Linux and macOS, and on Windows with a runtime that links OpenSSL. |
| `upload` | not implemented | | No transfer module. |
| `websocket` | partial | Browser `WebSocket` | Allow the server in `connect-src`. |
| `window-state` | mapped | `window` | The migrator sets `"state": true`; the runtime restores position, size and maximized state natively. The shim's direct save/restore exports remain partial (size via localStorage). |
| Community or app plugins | manual | | Port like app commands. |

## Frontend API

### `@tauri-apps/api`

Shim: `tureen-shim/api.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `core` | partial |  | Namespace of @tauri-apps/api/core. |
| `event` | partial |  | Namespace of @tauri-apps/api/event. |
| `window` | partial | `window:read` | Namespace of @tauri-apps/api/window. |
| `webviewWindow` | partial | `window:read` | Namespace of @tauri-apps/api/webviewWindow. |
| `webview` | partial | `window:read` | Namespace of @tauri-apps/api/webview. |
| `path` | partial | `path:read` | Namespace of @tauri-apps/api/path. |
| `app` | partial | `app:read` | Namespace of @tauri-apps/api/app. |
| `dpi` | mapped |  | Namespace of @tauri-apps/api/dpi. |
| `menu` | partial | `menu:set` | Namespace of @tauri-apps/api/menu. |
| `tray` | partial | `tray:set` | Namespace of @tauri-apps/api/tray. |
| `image` | partial |  | Namespace of @tauri-apps/api/image. |

### `@tauri-apps/api/app`

Shim: `tureen-shim/app.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `getName` | mapped | `app:read` | app.getInfo().name. |
| `getVersion` | mapped | `app:read` | app.getInfo().version. |
| `getIdentifier` | mapped | `app:read` | app.getInfo().id. |
| `getTauriVersion` | partial | `app:read` | Returns the Tureen runtime version. |
| `getBundleType` | not-implemented |  | No bundle type at run time. |
| `show` | not-implemented |  | macOS application visibility is not implemented. |
| `hide` | not-implemented |  | macOS application visibility is not implemented. |
| `setTheme` | not-implemented |  | App-wide appearance control is not implemented; use `Window.setTheme` for a window. |
| `defaultWindowIcon` | not-implemented |  | No image module. |
| `setDockVisibility` | not-implemented |  | Dock control is not implemented. |

### `@tauri-apps/api/core`

Shim: `tureen-shim/core.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `invoke` | mapped |  | Same call: dispatches app commands to tureen-shim/commands.ts (TypeScript ports) or to native operations named by --stubs; plugin:* commands reject. |
| `Channel` | partial |  | Local object with onmessage; a native operation cannot write to it, use events. |
| `isTauri` | mapped |  | Returns true inside a Tureen window. |
| `convertFileSrc` | mapped |  | Returns assetUrl(path): tureen://app/__tureen/file (or the dev asset origin) with Range and an fs:read check. `loadFileSrc` is an alias inside a Tureen window. |
| `transformCallback` | mapped |  | Delegates to `window.__TAURI_INTERNALS__.transformCallback`; callbacks are stored but only Tureen `listen` events reach the page. |
| `addPluginListener` | not-implemented |  | Mobile plugin events are not implemented. |
| `Resource` | partial |  | Local class; close() only forgets the id. |
| `PluginListener` | partial |  | Local class; unregister() does nothing. |
| `checkPermissions` | not-implemented |  | Mobile plugin permissions are not implemented. |
| `requestPermissions` | not-implemented |  | Mobile plugin permissions are not implemented. |
| `SERIALIZE_TO_IPC_FN` | mapped |  | Objects with this method are serialized through it. |

### `@tauri-apps/api/dpi`

Shim: `tureen-shim/dpi.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `LogicalSize` | mapped |  | Same class. |
| `PhysicalSize` | mapped |  | Same class. |
| `LogicalPosition` | mapped |  | Same class. |
| `PhysicalPosition` | mapped |  | Same class. |
| `Size` | mapped |  | Same class. |
| `Position` | mapped |  | Same class. |

### `@tauri-apps/api/event`

Shim: `tureen-shim/event.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `listen` | mapped |  | Same call; "/" in event names becomes "." because Tureen event names allow only [A-Za-z0-9_.:-]. |
| `once` | mapped |  | Same call. |
| `emit` | mapped | `event:emit` | Same call; an event scope in capabilities can restrict the names. |
| `emitTo` | partial | `event:emit` | The target must be a window label; other EventTarget kinds are ignored. |
| `TauriEvent` | partial | `dragdrop:receive` | DRAG_DROP maps to dragdrop.drop (dragdrop:receive); other window events never fire. |
| `UnlistenFn` | mapped |  | Type. |
| `Event` | mapped |  | Type. |
| `EventCallback` | mapped |  | Type. |
| `EventName` | mapped |  | Type. |
| `EventTarget` | mapped |  | Type. |
| `Options` | mapped |  | Type. |

### `@tauri-apps/api/image`

Shim: `tureen-shim/image.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `Image` | partial |  | Holds encoded bytes (PNG for tray and clipboard); rgba() and size() decode them in the page. |
| `transformImage` | partial |  | Accepts Image, bytes or a URL of a PNG in the page assets. |
| `ImageSize` | mapped |  | Type. |

### `@tauri-apps/api/menu`

Shim: `tureen-shim/menu.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `Menu` | partial | `menu:set` | setAsWindowMenu and popup map to menu.setWindowMenu and menu.popup; setAsAppMenu sets the window menu. |
| `MenuItem` | partial | `menu:set` | id, text, enabled, accelerator and action; later changes need setAsWindowMenu again. |
| `Submenu` | partial | `menu:set` | Nested items. |
| `CheckMenuItem` | partial | `menu:set` | checked is sent when the menu is set. |
| `PredefinedMenuItem` | partial | `menu:set` | Separator, and Copy, Cut, Paste, SelectAll, Undo, Redo, Quit and CloseWindow done in the page. |
| `IconMenuItem` | partial | `menu:set` | The icon is ignored. |
| `MenuItemOptions` | mapped |  | Type. |
| `SubmenuOptions` | mapped |  | Type. |
| `MenuOptions` | mapped |  | Type. |
| `CheckMenuItemOptions` | mapped |  | Type. |
| `PredefinedMenuItemOptions` | mapped |  | Type. |

### `@tauri-apps/api/path`

Shim: `tureen-shim/path.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `appDataDir` | mapped | `path:read` | Same directory role. |
| `appConfigDir` | mapped | `path:read` | Same directory role. |
| `appCacheDir` | mapped | `path:read` | Same directory role. |
| `appLogDir` | mapped | `path:read` | Same directory role. |
| `appLocalDataDir` | partial | `path:read` | Returns appDataDir: Tureen has no separate local data directory. |
| `homeDir` | mapped | `path:read` | Same directory. |
| `tempDir` | mapped | `path:read` | Same directory. |
| `resourceDir` | mapped | `path:read` | Same directory role. |
| `documentDir` | mapped | `path:read` | Same directory. |
| `downloadDir` | mapped | `path:read` | Same directory. |
| `resolveResource` | mapped | `path:read` | resourceDir joined with the path. |
| `join` | mapped |  | Lexical, in the page. |
| `normalize` | mapped |  | Lexical, in the page. |
| `resolve` | partial |  | Lexical; relative paths are not resolved against a working directory. |
| `dirname` | mapped |  | Lexical, in the page. |
| `basename` | mapped |  | Lexical, in the page. |
| `extname` | mapped |  | Lexical, in the page. |
| `isAbsolute` | mapped |  | Lexical, in the page. |
| `sep` | mapped |  | From os.info, "/" until it answers. |
| `delimiter` | mapped |  | From os.info, ":" until it answers. |
| `BaseDirectory` | partial |  | Same values; directories without a Tureen equivalent reject when resolved. |
| `audioDir` | not-implemented |  | No such directory in the path module. |
| `cacheDir` | not-implemented |  | Use appCacheDir. |
| `configDir` | not-implemented |  | Use appConfigDir. |
| `dataDir` | not-implemented |  | Use appDataDir. |
| `localDataDir` | not-implemented |  | Use appDataDir. |
| `desktopDir` | not-implemented |  | No such directory in the path module. |
| `executableDir` | not-implemented |  | No such directory in the path module. |
| `fontDir` | not-implemented |  | No such directory in the path module. |
| `pictureDir` | not-implemented |  | No such directory in the path module. |
| `publicDir` | not-implemented |  | No such directory in the path module. |
| `runtimeDir` | not-implemented |  | No such directory in the path module. |
| `templateDir` | not-implemented |  | No such directory in the path module. |
| `videoDir` | not-implemented |  | No such directory in the path module. |

### `@tauri-apps/api/tray`

Shim: `tureen-shim/tray.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `TrayIcon` | partial | `tray:set` | One tray icon: tooltip, menu and click action; the icon must be PNG bytes or a page URL; title, temp dir and template icons are ignored. |
| `TrayIconOptions` | partial |  | Type; id, icon, menu, tooltip and action apply. |
| `TrayIconEvent` | partial |  | Type; only Click events with button Left. |

### `@tauri-apps/api/webview`

Shim: `tureen-shim/webview.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `Webview` | partial | `window:read` | The WebView of a window; webview-only controls are logged no-ops. |
| `getCurrentWebview` | partial | `window:read` | The WebView of the current window. |
| `getAllWebviews` | partial | `window:read` | One WebView per window. |
| `WebviewOptions` | partial |  | Type; only url, title, width and height apply. |
| `DragDropEvent` | partial |  | Type; only drop events with paths. |

### `@tauri-apps/api/webviewWindow`

Shim: `tureen-shim/webviewWindow.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `WebviewWindow` | partial | `window:read` | A Window: one WebView per window; webview-only controls are logged no-ops. |
| `getCurrentWebviewWindow` | partial | `window:read` | Same as getCurrentWindow. |
| `getAllWebviewWindows` | partial | `window:read` | window.list. |
| `WebviewOptions` | partial |  | Type; only url, title, width, height and visible apply. |
| `WindowOptions` | partial |  | Type; only url, title, width, height and visible apply. |

### `@tauri-apps/api/window`

Shim: `tureen-shim/window.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `getCurrentWindow` | partial | `window:read` | Label from the page URL, confirmed by window.getInfo; see the Window rows. |
| `getAllWindows` | partial | `window:read` | window.list. |
| `Window` | partial | `window:read` | close, destroy, onCloseRequested, setTitle, setSize, setTheme, setFocus, show, hide, isVisible, title, innerSize, scale factor, theme, focus, resize and drag-drop events work; other controls are logged no-ops. `setTheme` requires `window:modify`, returns E_UNSUPPORTED for light/dark on Windows, and approximates with the global theme preference on GTK. |
| `currentMonitor` | partial |  | Built from window.screen; one monitor only. |
| `primaryMonitor` | partial |  | Built from window.screen; one monitor only. |
| `availableMonitors` | partial |  | Built from window.screen; one monitor only. |
| `monitorFromPoint` | partial |  | Built from window.screen; one monitor only. |
| `cursorPosition` | not-implemented |  | No cursor position outside page events. |
| `LogicalSize` | mapped |  | Same class. |
| `PhysicalSize` | mapped |  | Same class. |
| `LogicalPosition` | mapped |  | Same class. |
| `PhysicalPosition` | mapped |  | Same class. |
| `UserAttentionType` | mapped |  | Enum; requestUserAttention is a no-op. |
| `Effect` | mapped |  | Enum; effects are not implemented. |
| `EffectState` | mapped |  | Enum; effects are not implemented. |
| `ProgressBarStatus` | mapped |  | Enum; progress bars are not implemented. |
| `CloseRequestedEvent` | mapped |  | Type; onCloseRequested enables the runtime close guard. |
| `Theme` | mapped |  | Type. |
| `Monitor` | mapped |  | Type. |
| `WindowOptions` | partial |  | Type; only url, title, width, height and visible apply. |

### `@tauri-apps/plugin-autostart`

Shim: `tureen-shim/plugin-autostart.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `enable` | not-implemented |  | Starting at login is not implemented. |
| `disable` | not-implemented |  | Starting at login is not implemented. |
| `isEnabled` | not-implemented |  | Resolves to false: starting at login is not implemented. |

### `@tauri-apps/plugin-clipboard-manager`

Shim: `tureen-shim/plugin-clipboard-manager.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `readText` | mapped | `clipboard:read` | Same call. |
| `writeText` | mapped | `clipboard:write` | Same call; the label option is ignored. |
| `readImage` | partial | `clipboard:read` | Returns an object with rgba() and size() decoded from PNG in the page. |
| `writeImage` | partial | `clipboard:write` | Takes PNG bytes, a URL or RGBA with a size; encoded to PNG in the page. |
| `writeHtml` | mapped | `clipboard:write` | Same call. |
| `clear` | not-implemented |  | Clearing the clipboard is not implemented; write an empty string instead. |

### `@tauri-apps/plugin-deep-link`

Shim: `tureen-shim/plugin-deep-link.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `getCurrent` | mapped | `deeplink:read` | deeplink.getCurrent; null when empty. |
| `onOpenUrl` | mapped |  | The deeplink.open event, one URL per call. |
| `register` | not-implemented |  | Schemes come from modules.deeplink.schemes; run-time registration is not implemented. |
| `unregister` | not-implemented |  | Run-time registration is not implemented. |
| `isRegistered` | not-implemented |  | Run-time registration is not implemented. |

### `@tauri-apps/plugin-dialog`

Shim: `tureen-shim/plugin-dialog.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `open` | mapped | `dialog:open` | Same result shape; each chosen path becomes a session grant for fs. |
| `save` | mapped | `dialog:save` | Same result shape; the path becomes a session grant for fs. |
| `message` | partial | `dialog:message` | Custom button labels are ignored. |
| `ask` | partial | `dialog:message` | dialog.confirm; custom button labels are ignored. |
| `confirm` | partial | `dialog:message` | dialog.confirm; custom button labels are ignored. |
| `OpenDialogOptions` | mapped |  | Type. |
| `SaveDialogOptions` | mapped |  | Type. |
| `MessageDialogOptions` | mapped |  | Type. |
| `ConfirmDialogOptions` | mapped |  | Type. |
| `DialogFilter` | mapped |  | Type. |

### `@tauri-apps/plugin-fs`

Shim: `tureen-shim/plugin-fs.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `readTextFile` | mapped | `fs:read` | Same call; baseDir resolves through the path module. |
| `readFile` | mapped | `fs:read` | Same call; baseDir resolves through the path module. |
| `writeTextFile` | mapped | `fs:write` | Same call; append and createNew apply. |
| `writeFile` | mapped | `fs:write` | Same call; append and createNew apply; ReadableStream data is buffered. |
| `exists` | mapped | `fs:read` | Same call. |
| `stat` | partial | `fs:read` | isFile, isDirectory, isSymlink, size, mtime and readonly; other fields are null. |
| `lstat` | partial | `fs:read` | Same as stat. |
| `readDir` | mapped | `fs:read` | name, isFile, isDirectory and isSymlink. |
| `mkdir` | mapped | `fs:write` | Same call. |
| `remove` | mapped | `fs:write` | Same call. |
| `rename` | mapped | `fs:write` | Same call; both paths may use their own baseDir. |
| `copyFile` | mapped | `fs:write` | Same call. |
| `watch` | partial | `fs:read` | Debounced fs.watch; events carry paths and a create, modify or remove kind. |
| `watchImmediate` | partial | `fs:read` | Same as watch: the runtime debounces. |
| `readTextFileLines` | partial | `fs:read` | Reads the whole file, then yields lines. |
| `truncate` | partial | `fs:write` | Reads and rewrites the file in the page. |
| `open` | partial | `fs:read` | Returns a FileHandle over whole-file reads and writes. |
| `create` | partial | `fs:write` | Returns a FileHandle over an empty file. |
| `size` | mapped | `fs:read` | stat().size. |
| `FileHandle` | partial |  | read, write, seek, stat, truncate and close in the page; no locking. |
| `BaseDirectory` | partial |  | Same values as @tauri-apps/api/path. |
| `SeekMode` | mapped |  | Enum. |
| `FileInfo` | mapped |  | Type. |
| `DirEntry` | mapped |  | Type. |
| `WatchEvent` | partial |  | Type. |
| `UnwatchFn` | mapped |  | Type. |

### `@tauri-apps/plugin-global-shortcut`

Shim: `tureen-shim/plugin-global-shortcut.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `register` | partial |  | In-page fallback: fires only while a window of the app has keyboard focus; system-wide shortcuts are not implemented. |
| `registerAll` | partial |  | In-page fallback, as register. |
| `unregister` | mapped |  | Removes the in-page shortcut. |
| `unregisterAll` | mapped |  | Removes every in-page shortcut. |
| `isRegistered` | mapped |  | In-page registrations. |
| `ShortcutEvent` | mapped |  | Type. |
| `ShortcutHandler` | mapped |  | Type. |

### `@tauri-apps/plugin-http`

Shim: `tureen-shim/plugin-http.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `fetch` | partial | `http:fetch` | Returns a Response built from http.fetch; bodies are buffered (maxBytes), no streaming; the URL must match capabilities[].scopes.http. |
| `ClientOptions` | partial |  | Type; connectTimeout and maxRedirections apply, proxy is ignored. |

### `@tauri-apps/plugin-log`

Shim: `tureen-shim/plugin-log.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `trace` | mapped | `log:write` | log.write with level trace. |
| `debug` | mapped | `log:write` | log.write with level debug. |
| `info` | mapped | `log:write` | log.write with level info. |
| `warn` | mapped | `log:write` | log.write with level warn. |
| `error` | mapped | `log:write` | log.write with level error. |
| `attachConsole` | partial |  | Returns a detach function; runtime logs are read with tureen logs, not forwarded to the console. |
| `attachLogger` | partial |  | Returns a detach function; runtime logs are not forwarded to the page. |
| `LogOptions` | mapped |  | Type; file, line and keyValues go to fields. |
| `LogLevel` | mapped |  | Enum. |

### `@tauri-apps/plugin-notification`

Shim: `tureen-shim/plugin-notification.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `sendNotification` | mapped | `notification:show` | title and body; icons, sounds, actions and schedules are ignored. |
| `isPermissionGranted` | mapped | `notification:show` | notification.permissionState() === "granted". |
| `requestPermission` | partial | `notification:show` | Returns the current state; the system decides, there is no prompt. |
| `onAction` | partial |  | notification.click with the notification id. |
| `registerActionTypes` | not-implemented |  | Notification actions are not implemented. |
| `createChannel` | not-implemented |  | Notification channels are mobile only. |
| `channels` | not-implemented |  | Notification channels are mobile only. |
| `removeChannel` | not-implemented |  | Notification channels are mobile only. |
| `pending` | not-implemented |  | Scheduled notifications are not implemented. |
| `active` | not-implemented |  | Listing notifications is not implemented. |
| `cancel` | not-implemented |  | Cancelling notifications is not implemented. |
| `cancelAll` | not-implemented |  | Cancelling notifications is not implemented. |
| `removeActive` | not-implemented |  | Removing notifications is not implemented. |
| `removeAllActive` | not-implemented |  | Removing notifications is not implemented. |
| `onNotificationReceived` | not-implemented |  | Delivery events are not implemented. |
| `Options` | mapped |  | Type. |
| `Importance` | mapped |  | Enum. |
| `Visibility` | mapped |  | Enum. |

### `@tauri-apps/plugin-opener`

Shim: `tureen-shim/plugin-opener.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `openUrl` | mapped | `shell:open` | Same call; the URL must match capabilities[].scopes.shell. |
| `openPath` | mapped | `shell:open` | Opens an existing file or folder in the `fs:read` scope; `openWith` is ignored because Tureen never launches a program. |
| `revealItemInDir` | mapped | `shell:open` | One `shell.reveal` call per path; Linux opens the containing folder when the file manager implements no reveal interface. |

### `@tauri-apps/plugin-os`

Shim: `tureen-shim/plugin-os.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `platform` | partial | `os:read` | Synchronous: guessed from the user agent until os.info answers. |
| `type` | partial | `os:read` | Synchronous: guessed from the user agent until os.info answers. |
| `family` | partial | `os:read` | Synchronous: guessed from the user agent until os.info answers. |
| `arch` | partial | `os:read` | Synchronous: x86_64 until os.info answers; x64 and arm64 only. |
| `version` | partial | `os:read` | Synchronous: empty until os.info answers. |
| `locale` | mapped | `os:read` | os.info().locale. |
| `eol` | partial | `os:read` | Synchronous: guessed from the user agent until os.info answers. |
| `exeExtension` | partial | `os:read` | Synchronous: guessed from the user agent until os.info answers. |
| `hostname` | not-implemented |  | Resolves to null: the host name is not exposed. |
| `Platform` | mapped |  | Type. |
| `Arch` | mapped |  | Type. |
| `OsType` | mapped |  | Type. |
| `Family` | mapped |  | Type. |

### `@tauri-apps/plugin-positioner`

Shim: `tureen-shim/plugin-positioner.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `moveWindow` | not-implemented |  | Window positions are not implemented; logged no-op. |
| `moveWindowConstrained` | not-implemented |  | Window positions are not implemented; logged no-op. |
| `handleIconState` | not-implemented |  | Tray positions are not reported; logged no-op. |
| `Position` | mapped |  | Enum. |

### `@tauri-apps/plugin-process`

Shim: `tureen-shim/plugin-process.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `exit` | mapped | `app:exit` | app.exit. |
| `relaunch` | not-implemented |  | Restarting the app is not implemented. |

### `@tauri-apps/plugin-shell`

Shim: `tureen-shim/plugin-shell.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `Command` | partial | `process:run` | Command.create(name, args).execute() and spawn() call process.run and process.spawn; name is a command declared in modules.process.commands (Linux and macOS). Command.sidecar rejects: use the command name that migration declares. |
| `Child` | partial | `process:spawn` | write and kill over process.write and process.kill. |
| `open` | mapped | `shell:open` | shell.open for URLs allowed by capabilities[].scopes.shell. |
| `EventEmitter` | mapped |  | Local class. |
| `ChildProcess` | mapped |  | Type. |
| `SpawnOptions` | partial |  | Type; cwd, env and encoding are fixed by the declared command. |

### `@tauri-apps/plugin-sql`

Shim: `tureen-shim/plugin-sql.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `default` | not-implemented |  | The sql module is not implemented: Database.load rejects; use store, a native operation or a declared process command. |
| `QueryResult` | mapped |  | Type. |

### `@tauri-apps/plugin-store`

Shim: `tureen-shim/plugin-store.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `load` | mapped | `store:read` | The file name becomes the store name ("settings.json" -> "settings"); list it in capabilities[].scopes.store. |
| `getStore` | mapped | `store:read` | Same as load. |
| `Store` | partial | `store:write` | get, set, has, delete, clear, reset, keys, values, entries, length; writes persist at once, save and reload do nothing. |
| `LazyStore` | partial | `store:write` | Same as Store. |
| `StoreOptions` | partial |  | Type; defaults apply, autoSave and serializers are ignored. |

### `@tauri-apps/plugin-updater`

Shim: `tureen-shim/plugin-updater.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `check` | partial | `updater:check` | Returns an Update or null; signed manifests from modules.updater on Linux and macOS, and on Windows with a runtime that links OpenSSL; headers, timeout and target are ignored. |
| `Update` | partial | `updater:install` | install and downloadAndInstall verify the checked manifest; separate download is not supported. |
| `DownloadEvent` | partial |  | Started, Progress per verified file and Finished after successful staging. |

### `@tauri-apps/plugin-websocket`

Shim: `tureen-shim/plugin-websocket.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `default` | partial |  | The WebView WebSocket: add the URL to security.csp connect-src; custom headers are not supported. |
| `Message` | mapped |  | Type. |
| `ConnectionConfig` | partial |  | Type; headers and limits are ignored. |

### `@tauri-apps/plugin-window-state`

Shim: `tureen-shim/plugin-window-state.ts`.

| Export | Status | Permission | Notes |
| --- | --- | --- | --- |
| `saveWindowState` | partial | `window:read` | Saves the size of the current window in localStorage; use `"state": true` for native position, size and maximized restore. |
| `restoreStateCurrent` | partial | `window:modify` | Restores the saved size of the current window. |
| `restoreState` | partial | `window:modify` | Restores the saved size of a window by label. |
| `filename` | mapped |  | Returns the localStorage key prefix. |
| `StateFlags` | mapped |  | Enum; only SIZE applies. |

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
| `core:default` | `app:read`, `path:read`, `window:read`, `event:emit` (the migrator grants them). Remove what the app does not call. `listen` needs no permission. |
| `core:event:allow-emit`, `allow-emit-to` | `event:emit`; an optional `scopes.event.allow` restricts the names |
| `<plugin>:deny-<x>` | `deny: ["<the Tureen permission of allow-<x>>"]`: coarser than the Tauri command, never weaker. A deny without equivalent withholds all grants. |
| `core:window:allow-close` / `allow-create` / `allow-set-title`, `allow-set-size`, `allow-set-focus`, `allow-show`, `allow-hide` | `window:close` / `window:create` / `window:modify`, with a `window` scope of labels |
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
| `store:*` | `store:read`, `store:write`; an optional `scopes.store` restricts store names |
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
| `app.windows[]` `label`, `title`, `width`, `height` | `windows[]` |
| `app.windows[].visible: false` | `windows[].visible: false`, except on the first window; `show()` and `hide()` need `window:modify` |
| `app.windows[].url` | `/` for `index.html`; `/<route>/` for client routes, copied by `postbuild.mjs --route` |
| `app.windows[]` `minWidth`, `minHeight`, `center`, `backgroundColor`, `titleBarStyle`, `hiddenTitle`, `theme`, `preventOverflow` | Same keys; `titleBarStyle: "transparent"` becomes `"hidden"` |
| Other window options (`decorations`, `transparent`, `resizable`, `x`, ...) | Not implemented |
| `app.security.csp` (string) | `security.csp`; inline scripts are moved to files by `postbuild.mjs` |
| `app.security.csp` null | Tureen default CSP (`script-src 'self'`) |
| `app.security.assetProtocol` | Built in: `assetUrl` and `convertFileSrc` serve local files with `fs:read`; the Tauri scope object is not copied |
| `build.devUrl` with a root Vite config | `frontend.root: "."`, `frontend.devServer: "vite"` |
| `build.devUrl` (loopback) without Vite | `frontend.devUrl` |
| `build.frontendDist` | `frontend.dist` |
| `build.beforeBuildCommand` | `frontend.buildCommand` followed by `node tureen-shim/postbuild.mjs <dist>` |
| `plugins.deep-link.desktop.schemes` | `modules.deeplink.schemes` |
| `bundle.externalBin` | `bundle.externalBin`, project-relative; `<name>-<target-triple>` variants are resolved when the declared path is absent |
| `bundle.resources` | `bundle.resources`; files and directories keep their project-relative path; globs and target remaps are manual |
| `bundle.icon` | `bundle.icon`: the first `.icns` entry; other formats are reported |
| `bundle.copyright` | Same key |
| `bundle.macOS.minimumSystemVersion`, `bundle.macOS.category` | `bundle.macos.minimumSystemVersion`, `bundle.macos.category` |
| `bundle.targets`, `bundle.macOS.dmg`, signing settings | Manual: `tureen build --format app\|dmg`, `--codesign` and `--notarize` |
| Other `bundle.*` keys | Manual or not implemented; see the migration report |
| `plugins.*` | `modules.*` where a module has settings (`process`, `deeplink`, `updater`); otherwise none |

### Sidecars and custom URI schemes

| Tauri | Tureen |
| --- | --- |
| `bundle.externalBin: ["binaries/name"]` with `<name>-<target-triple>` files | `bundle.externalBin` lists the found target files, project-relative; Tureen stages each basename next to the executable |
| `Command::new_sidecar("name")` | `bundle.externalBin` entry plus a `modules.process.commands` skeleton: `$EXEDIR/<staged basename>` candidates, the bare name as the `PATH` fallback, and `args: []`. Review args, env and cwd; a dynamic name is manual |
| `Command.sidecar("name")` in the page | Rejects: call `Command.create("<command>", args)` with the declared command name |
| `register_uri_scheme_protocol` that reads local files (`std::fs`, `File`, `tokio::fs`) | Built-in asset protocol: `assetUrl(path)` / `convertFileSrc`, `tureen://app/__tureen/file` with Range and `fs:read` |
| Another `register_uri_scheme_protocol` | Manual: keep it in a custom host, or serve its files with `assetUrl` |
| `app.emit(name, payload)` | `event.emit` from the page (the event shim); a Rust emit is manual (`rt.emit` in a custom host) |
