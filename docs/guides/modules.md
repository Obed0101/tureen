# Using the standard modules

One short example per Phase 6 module, written against the
[`@tureen/api` SDK](../../sdk/api/README.md). The full signatures, limits and
error codes are in the [generated reference](../reference/README.md); the
security rules are in the
[security model](../../specs/security/SECURITY_MODEL.md#phase-6-implementation).

Every example needs the permission and scope shown next to it in a
capability of `tureen.json`. Three complete apps use these modules and run
as self-tests in CI:

- [`todo`](../../runtime/apps/todo/): `store`, `dialog.save`,
  `dialog.confirm`, `menu` with accelerators, `notification`.
- [`files`](../../runtime/apps/files/): folder picks with session grants,
  `fs.readDir`, `fs.watch`, `dragdrop`, `clipboard`, `shell`.
- [`desktop`](../../runtime/apps/desktop/): every module, including
  `tray`, `process`, `http`, `deeplink`, `updater` and `log`.

Platform support: all modules work on Linux. On macOS all modules work
except single-instance forwarding; notifications need an `.app` bundle.
On Windows all of them work except `process` and single instance; the
updater needs a runtime built with OpenSSL. See the
[module catalog](../../specs/core/API_DESIGN.md#module-catalog).

## fs

Permissions `fs:read`, `fs:write`; scope `fs` (paths).

```jsonc
"scopes": { "fs": { "allow": ["$APPDATA/**"] } }
```

```ts
import { fs, path } from "@tureen/api";

const file = (await path.appDataDir()) + "/notes.txt";
await fs.writeTextFile({ path: file, contents: "hello" });
const text = await fs.readTextFile({ path: file });

const watch = await fs.watch({ path: await path.appDataDir(), recursive: true });
const stop = fs.onChange((e) => console.log(e.watch, e.changes));
// later: await fs.unwatch({ watch }); stop();
```

## dialog

Permissions `dialog:open`, `dialog:save`, `dialog:message`,
`dialog:grants`. A path the user picks is readable (open) or readable and
writable (save) by this window until the window closes or the grant is
revoked, even outside the `fs` scope. Add `persist: true` to keep the grant
across restarts; persisted picks are stored per manifest window label in
`$APPDATA/.tureen/grants.json` and still need the window's `fs:read`
permission (open) or `fs:read` and `fs:write` (save). `listGrants` reports
`persisted` and `addedAt`; a save pick appears twice for the same path, once
with access `read` and once with access `write`. Repeated picks do not add
duplicate grants.

```ts
import { dialog, fs } from "@tureen/api";

// A project reopens its media without asking again.
const [picked] = await dialog.open({ filters: [{ name: "Video", extensions: ["mp4"] }], persist: true });
if (picked) console.log(await fs.stat({ path: picked }));

if (await dialog.confirm({ message: "Delete all items?" })) {
  /* ... */
}

for (const g of await dialog.listGrants()) await dialog.revokeGrant({ id: g.id });
```

## window

Permissions `window:read`, `window:modify`, `window:create`, `window:close`;
scope `window` (labels). Without a label, an operation targets the calling
window. The close guard asks the page before the native close button,
Cmd+W, `window.close` and app quit close the window:

```ts
import { window as win } from "@tureen/api";

await win.setCloseGuard({ enabled: true });
const off = win.onCloseRequested(async () => {
  if (await save()) {
    await win.close({ force: true });  // the page allowed the close
  } else {
    await win.cancelClose();  // keep the window open
  }
});
```

`window.close` defaults to `force: false`, so it asks the guard too. A
second request while one is pending emits no second event and does not
time out. A quit asks every guarded window and is cancelled if one stays
open. The Tauri shim's `destroy()` force-closes; `close()` keeps Tauri
semantics. `window.getInfo` (and `window.list`) reports `fullscreen`, the
native macOS green-button state; Windows has no query and reports `false`.
`window.create` accepts `trafficLightPosition` on macOS; a `tureen.json`
window sets it there too. The Tauri shim's `isFullscreen()` reads it.

## clipboard

Permissions `clipboard:read`, `clipboard:write`.

```ts
import { clipboard } from "@tureen/api";

await clipboard.writeText({ text: "copied" });
await clipboard.writeHtml({ html: "<b>bold</b>", text: "bold" });
const png = await clipboard.readImage(); // PNG bytes
```

## shell

Permission `shell:open`; scope `shell` (URLs). `shell.open` takes exactly
one of `url` or `path`. A `path` must exist, be absolute, resolve to a
regular file or folder, and pass `fs:read`; programs and application
bundles are refused. `shell.reveal` shows an existing path in the file
manager under the same checks.

```jsonc
"scopes": { "shell": { "allow": ["https://example.org/**"] } }
```

```ts
import { shell } from "@tureen/api";

await shell.open({ url: "https://example.org/help" });
await shell.open({ path: "/data/notes/readme.pdf" });
await shell.reveal({ path: "/data/exports/clip.mp4" });
```

## os

Permission `os:read`.

```ts
import { os } from "@tureen/api";

const info = await os.info();
const { accent } = await os.accentColor(); // "#RRGGBB" when the platform reports one; null on Linux
```

## notification

Permission `notification:show`.

```ts
import { notification } from "@tureen/api";

if ((await notification.permissionState()) === "granted") {
  const id = await notification.show({ title: "Export done", body: "3 items" });
  notification.onClick((e) => e.id === id && console.log("clicked"));
}
```

## menu

Permission `menu:set`.

```ts
import { menu } from "@tureen/api";

await menu.setWindowMenu({
  items: [{ label: "File", items: [{ id: "export", label: "Export", accelerator: "Ctrl+E" }] }],
});
menu.onClick((e) => console.log("menu", e.id));

const choice = await menu.popup({ items: [{ id: "copy", label: "Copy" }] }); // "" if dismissed
```

## dragdrop

Permission `dragdrop:receive`. A file drag emits `dragdrop.enter`, zero or
more `dragdrop.over`, and then `dragdrop.drop` or `dragdrop.leave`. Each
payload has `paths` and, when the platform reports it, `position`
(`{x, y}` physical pixels from the page's top-left corner). Enter, over
and leave never add a grant. Dropped paths outside what `fs:read` allows
are withheld and counted in `denied`; `grant: "session"` or `"persistent"`
turns a delivered drop into a user grant before `dragdrop.drop` is sent;
deny rules, a missing `fs:read` permission and reserved paths are never
granted. GTK and Windows report no paths before the drop. Enabling again
without `grant` keeps the mode already set, so a client that enables drops
on every subscription does not reset a persistent grant; the first enable
defaults to `none`. `disable` clears the mode.

```ts
import { dragdrop } from "@tureen/api";

await dragdrop.enable({ grant: "session" });
dragdrop.onEnter((e) => console.log("enter", e.position));
dragdrop.onOver((e) => console.log("over", e.position));
dragdrop.onLeave((e) => console.log("leave", e.position));
dragdrop.onDrop((e) => console.log(e.paths, e.denied, e.position));
```

## tray

Permission `tray:set`. The icon is PNG bytes.

```ts
import { tray } from "@tureen/api";

const icon = await (await fetch("/icon.png")).arrayBuffer();
await tray.set({ tooltip: "My app", items: [{ id: "quit", label: "Quit" }] }, icon);
tray.onClick(() => console.log("tray clicked"));
tray.onMenu((e) => console.log("tray menu", e.id));
```

## process

Permissions `process:run`, `process:spawn`; scope `process` (command
names). Commands and their argument rules are declared in `modules`; the
page passes only the variable arguments. A command that opts in with
`allowOverride` also uses `process:configure` for the override operations.
The override path must be in the calling window's `fs:read` scope; a dialog
pick creates that grant, so point the override at a path the user selected.

`program` is one candidate or an array of up to 16. A candidate is an
absolute path, a path under `$EXEDIR`, `$RESOURCE` or `$APPDATA`, or a bare
name resolved in `PATH`. The first existing, executable regular file wins,
so a build uses the bundled copy and `tureen dev` falls back to `PATH`. Only
those three variables expand for programs. Add `process:configure` to the
capability only when the page needs the override operations.

```jsonc
"modules": { "process": { "commands": {
  "uname": { "program": ["$EXEDIR/uname", "uname"], "args": [{ "enum": ["-s", "-m"] }] },
  "ffmpeg": {
    "program": ["$EXEDIR/ffmpeg", "$RESOURCE/bin/ffmpeg", "ffmpeg"],
    "allowOverride": true,
    "args": ["-hide_banner", { "path": "read" }]
  }
} } },
"scopes": { "process": { "allow": ["uname", "ffmpeg"] } }
```

```ts
import { dialog, process } from "@tureen/api";

const r = await process.run({ command: "uname", args: ["-s"], timeoutMs: 5000 });
console.log(r.code, r.stdout);

// A command with allowOverride may use a binary the user picked. The path
// must be absolute and executable; the runtime follows symlinks and stores
// the canonical path in a runtime-private file ($APPDATA/.tureen, mode 0600)
// that the page cannot read or write through fs.
const [picked] = await dialog.open({ filters: [{ name: "Executable", extensions: ["*"] }] });
if (picked) await process.setProgramOverride({ command: "ffmpeg", path: picked });
await process.clearProgramOverride({ command: "ffmpeg" });
```

## http

Permission `http:fetch`; scope `http` (URLs, required). Redirects are
checked against the scope too.

```jsonc
"scopes": { "http": { "allow": ["https://api.example.com/**"] } }
```

```ts
import { http } from "@tureen/api";

const r = await http.fetch({ url: "https://api.example.com/items", headers: { Accept: "application/json" } });
const items = JSON.parse(r.body);
```

## store

Permissions `store:read`, `store:write`; scope `store` (store names).

```jsonc
"scopes": { "store": { "allow": ["default"] } }
```

```ts
import { store } from "@tureen/api";

await store.set({ key: "theme", value: { dark: true } });
const theme = await store.get({ key: "theme" });
await store.delete({ key: "theme" });
```

## deeplink

Permission `deeplink:read`. Schemes are declared in `modules`. With
`singleInstance` (Linux), launching the app again with a link hands the
link to the running instance, which receives `deeplink.open`.

```jsonc
"modules": { "deeplink": { "schemes": ["notes"], "singleInstance": true } }
```

```ts
import { deeplink } from "@tureen/api";

for (const url of await deeplink.getCurrent()) console.log("opened with", url);
deeplink.onOpen((e) => console.log("opened with", e.url));
```

## updater

Permissions `updater:check`, `updater:install`. The endpoint and the
minisign public keys are declared in `modules`; an update that fails the
signature or hash checks fails with `E_SIGNATURE`.

```jsonc
"modules": { "updater": {
  "endpoint": "https://updates.example.com/notes/{target}.json",
  "pubkeys": ["RW..."]
} }
```

`{target}` in the endpoint becomes the platform of the running app
(`linux-x64`, `windows-x64`, `macos-arm64`, ...), so one configuration
serves every platform. `updater.install` writes the new version to a
second slot next to the running one. The next start runs it as a trial:
if its first page from `tureen://app` does not load within 30 seconds,
the app starts the previous version and keeps it. Linux, Windows and
macOS use the same slots; on macOS they live in `Contents/MacOS`, which
breaks the bundle's code signature (see
[runtime results](../../runtime/RESULTS.md#updater-on-windows-and-macos)).
[Ship updates](updates.md) shows how to publish an update with
`tureen publish`.

```ts
import { updater } from "@tureen/api";

const u = await updater.check();
if (u.available) {
  const r = await updater.install();
  if (r.restartRequired) console.log("restart to use", r.version);
}
```

## log

Permission `log:write`. Lines are JSON in the app's log directory and on
standard error.

```ts
import { log } from "@tureen/api";

await log.write({ level: "info", message: "export finished", fields: { items: 3 } });
```

## surface (experimental)

Permissions `surface:read`, `surface:control`; scope `window` (value on the
optional `window` label). This is an **experimental presentation-only
first slice**: no application can supply its own frames until producer
integration, and no production platform backend is available yet. macOS
failed the S0a public-API transparency gate and returns `available: false`
(`public-api-transparency-unavailable`) / `E_UNSUPPORTED`; Linux and Windows
report pending-spike reasons. Minimal profile has no `surface` module.

```ts
import { surface, trackSurfaceElement } from "@tureen/api";

const caps = await surface.getCapabilities();
if (caps.available) {
  const placeholder = document.querySelector("#preview")!;
  await surface.create({
    id: "preview",
    width: 1920,
    height: 1080,
    rect: { x: 0, y: 0, width: 960, height: 540 },
  });
  const stop = trackSurfaceElement("preview", placeholder, { cornerRadius: 8 });
  // On teardown: stop(); await surface.destroy({ id: "preview" });
}
```

`surface.getCapabilities` requires `surface:read` and the window scope.
`os.supports("surface.create")` only checks the compiled platform table; use
`getCapabilities()` and fall back to WebGL2 + WebCodecs when unavailable.
The full contract, screenshot incompleteness rules and platform matrix are
in [NATIVE_SURFACES](../../specs/core/NATIVE_SURFACES.md).
