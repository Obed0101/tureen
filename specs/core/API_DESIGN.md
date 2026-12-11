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

## Naming

| Item | Convention | Example |
|---|---|---|
| Module | lowercase noun | `fs`, `dialog`, `window` |
| Operation | `module.verbNoun` | `fs.readTextFile`, `window.setTitle` |
| Event | `module:event-name` | `window:focus-changed` |
| Permission | `module:action` | `fs:read`, `shell:spawn` |
| Error code | `E_UPPER_SNAKE` | `E_NOT_FOUND` |
| Config keys | camelCase | `app.windows[0].minWidth` |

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

## Module catalog

Tier legend: **core** = in every runtime; **std** = in the `standard` profile;
**opt** = optional module; **dev** = dev runtime only.

| Module | Tier | Scope (first version) | Notes |
|---|---|---|---|
| `app` | core | info, exit, restart, lifecycle events, single instance | |
| `window` | core | create/close, multi-window, size/position, show/hide, decorations, transparency, fullscreen, focus, events | multi-webview later |
| `event` | core | emit/listen across windows and native | |
| `path` | core | app data/config/cache/log dirs, home, temp, resource dir | no filesystem access by itself |
| `os` | core | platform, arch, version, locale, `supports()` | |
| `fs` | std | read/write text and bytes, stat, readDir, mkdir, remove, rename, watch, streams | path scopes mandatory |
| `dialog` | std | open/save file, message, confirm | |
| `clipboard` | std | text, image, HTML | |
| `shell` | std | `open` URL/path with default handler | spawn lives in `process` |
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
| `dragdrop` | std | file drop events with paths gated by scopes | core until Phase 6; it needs a window and the `fs` scope |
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
streams (whole files only), sidecars and binary stdio in `process` (output
arrives as UTF-8 text events), streaming in `http`, single-instance
forwarding of deep links outside Linux, and registering deep-link schemes
with the OS at install time.

Profiles: the release runtime (`tureen-runtime`) is built with the
`minimal` profile (core modules only) unless CMake sets
`TUREEN_RUNTIME_PROFILE` to `standard` (core and std) or `full` (all
modules). Sample apps and the dev runtime use `full`
([ADR 0010](../decisions/0010-module-settings-and-session-grants.md)).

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
  "bundle": { "targets": ["app", "dmg", "msi", "appimage"], "icon": "icons/icon.png" }
}
```

Rules: unknown keys are errors; every key is documented in the schema;
`tureen doctor` explains every validation error with a fix.

Phase 3 status: the runtime and `tureen permissions` parse `app`, `windows`,
`capabilities` and `security.csp` with these rules
([`manifest.cpp`](../../runtime/src/core/manifest.cpp)); errors name the key,
for example `windows[0].label: duplicate "main"`. `frontend`, `bundle` and
`plugins` must be objects and are validated by the phases that use them.

Windows: each entry of `windows` accepts `label`, `title`, `url`, `width`,
`height` and `visible` (default `true`). Every entry opens at start, in
`tureen dev` and in packaged apps; an entry with `"visible": false` opens
hidden and loads its page. `window.show` and `window.hide` change the
visibility without closing the window, and `window.create` accepts
`visible`. They need `window:modify` (`window:create` for `window.create`)
with the usual `window` scope of labels; no default grant changes. In
`tureen dev` with a dev server, `window.create` loads its page from the
dev server origin, as the `windows` entries do. Mobile runtimes open the
first entry only and ignore `visible`; `window.show` and `window.hide` are
desktop operations (`E_UNSUPPORTED` elsewhere).

Phase 4 and 5 status: `frontend` accepts `root`, `devServer` (`vite` or
`none`), `devUrl`, `dist` (a relative path inside the project; default:
`root`) and `buildCommand` (one line, at most 1024 bytes, run with `sh -c` by
`tureen build`). `devCommand` is **not implemented**: `tureen dev` starts
Vite itself. `tureen doctor` reports validation errors with a fix
([DEVELOPER_EXPERIENCE](../product/DEVELOPER_EXPERIENCE.md#implementation-status-phase-4)).
`bundle` is parsed as an object but not used: `tureen build` produces one
format per OS ([RUNTIME_DISTRIBUTION](RUNTIME_DISTRIBUTION.md#implementation-status-phase-5)).
The published JSON Schema is **not implemented** yet.

Phase 6 status: `modules` holds settings that are not permissions, for the
three modules that need them. Unknown modules and keys are errors.

```jsonc
"modules": {
  "process": { "commands": { "convert": {
    "program": "/usr/bin/convert",            // absolute, or a name looked up in PATH
    "args": ["-resize", { "enum": ["50%", "25%"] }, { "path": "read" }, { "path": "write" }],
    "env": { "LC_ALL": "C" }, "inheritEnv": ["HOME"], "cwd": "/tmp"
  } } },
  "deeplink": { "schemes": ["notes"], "singleInstance": true },
  "updater": { "endpoint": "https://updates.example.com/notes.json", "pubkeys": ["RW..."] }
}
```

`process.run` and `process.spawn` take a command name and only the
variable arguments; literals come from the manifest. The dev runtime
refuses a reload that changes `modules` and asks for a restart.

## Versioning and stability

- Semantic Versioning for the CLI, runtime and every `@tureen/*` package; they
  are released together with the same version number until 1.0.
- Every operation has `stability`: `experimental`, `stable`, `deprecated`.
  Stable operations are not removed before the next major version.
- The IPC wire protocol carries a version; a runtime rejects incompatible SDKs
  with a clear error instead of misbehaving.
- The plugin C ABI has its own version, described in
  [PLUGIN_SYSTEM](PLUGIN_SYSTEM.md#abi-stability).

## Documentation generation

Reference docs, `llms.txt` and agent-oriented command docs are generated from
operation definitions and checked in CI for drift.
