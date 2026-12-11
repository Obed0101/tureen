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
`dialog:grants`. A path the user picks is readable (open) or writable
(save) by this window until the window closes or the grant is revoked,
even outside the `fs` scope.

```ts
import { dialog, fs } from "@tureen/api";

const [picked] = await dialog.open({ filters: [{ name: "Text", extensions: ["txt"] }] });
if (picked) console.log(await fs.readTextFile({ path: picked }));

if (await dialog.confirm({ message: "Delete all items?" })) {
  /* ... */
}

for (const g of await dialog.listGrants()) await dialog.revokeGrant({ id: g.id });
```

## clipboard

Permissions `clipboard:read`, `clipboard:write`.

```ts
import { clipboard } from "@tureen/api";

await clipboard.writeText({ text: "copied" });
await clipboard.writeHtml({ html: "<b>bold</b>", text: "bold" });
const png = await clipboard.readImage(); // PNG bytes
```

## shell

Permission `shell:open`; scope `shell` (URLs).

```jsonc
"scopes": { "shell": { "allow": ["https://example.org/**"] } }
```

```ts
import { shell } from "@tureen/api";

await shell.open({ url: "https://example.org/help" });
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

Permission `dragdrop:receive`. Dropped paths outside what `fs:read` allows
are withheld and counted in `denied`.

```ts
import { dragdrop } from "@tureen/api";

await dragdrop.enable();
dragdrop.onDrop((e) => console.log(e.paths, e.denied));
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
page passes only the variable arguments.

```jsonc
"modules": { "process": { "commands": {
  "uname": { "program": "uname", "args": [{ "enum": ["-s", "-m"] }] }
} } },
"scopes": { "process": { "allow": ["uname"] } }
```

```ts
import { process } from "@tureen/api";

const r = await process.run({ command: "uname", args: ["-s"], timeoutMs: 5000 });
console.log(r.code, r.stdout);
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
