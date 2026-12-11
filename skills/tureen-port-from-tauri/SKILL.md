---
name: tureen-port-from-tauri
license: MIT OR Apache-2.0
description: >-
  Port a Tauri v2 app (Rust backend, @tauri-apps/api frontend) to Tureen
  (prebuilt C++ runtime, @tureen/api SDK). Use when asked to migrate, port or
  convert a Tauri project, map #[tauri::command] functions, Tauri plugins,
  capabilities or tauri.conf.json to Tureen, or to explain which Tauri
  features Tureen lacks.
---

# Port a Tauri v2 app to Tureen

Tureen ships a prebuilt runtime. There is no Rust in a Tureen app and the
runtime does not load app code yet: the plugin C ABI is frozen, but plugin
discovery and loading are **not implemented**
([ADR 0011](../../specs/decisions/0011-plugin-c-abi-v1.md)). Every
`#[tauri::command]` therefore needs one of three ports, in this order of
preference:

1. **TypeScript over SDK modules.** Most commands only read files, call HTTP,
   use a store or show dialogs. Move the logic to the frontend and call
   `fs`, `http`, `store`, `dialog` and the other modules. This works with the
   prebuilt runtime, `tureen dev` and `tureen test`.
2. **A declared process command.** For logic that must stay native, build a
   small helper executable and declare it in `modules.process.commands`.
   The page calls `process.run` with typed arguments. POSIX only; sidecar
   bundling is **not implemented**, so the program must be on `PATH` or an
   absolute path.
3. **Native C++ operations.** `tureen migrate --stubs` writes operation
   definitions and C++ handler skeletons. They run only in a custom host that
   links the runtime, like the apps in `runtime/apps`. Use this only if the
   user accepts building the runtime from source.

Never invent a Tureen API. Check the operation reference in
[docs/reference](../../docs/reference/README.md) and the module guide in
[docs/guides/modules.md](../../docs/guides/modules.md) before using an
operation. Say "not implemented" when Tureen has no equivalent.

## Workflow

Work on a clean checkout of the Tauri project, on a new branch. Do not run
the project's build scripts or package scripts to inspect it.

```sh
tureen migrate --from tauri <dir> --report --json > port-report.json
tureen migrate --from tauri <dir> --write
npm install && tureen dev
# port each entry of tureen-shim/commands.ts
tureen migrate --from tauri <dir> --check
```

### 1. Inventory

The report is read-only. Every row has `file`, `line` (`0` means the whole
file), `item`, `status`, `tureen`, `note` and `docs`, a link to the section
of [docs/guides/migrating.md](../../docs/guides/migrating.md) that explains
it. Statuses:

| Status | Meaning |
| --- | --- |
| `mapped` | Same behavior through the shims or the configuration. |
| `partial` | Works with the limits in `note`. No-ops warn once in the console. |
| `manual` | Needs a port decision (commands, native Rust, app plugins). |
| `not-implemented` | No Tureen equivalent. Has an `issue` title; listed again in `gaps`. |
| `n.a.` | Not needed in Tureen. |

Sections: `commands` (parameters, injected types, result schemas),
`invokes`, `events`, `plugins` (Cargo.toml, Rust and imports),
`capabilities`, `frontend` imports, `native` Rust (state, setup hooks,
`std::fs`, `Command`, URI schemes) and `project` (configuration, window
options, inline scripts, client routers, stores). `suggested` lists the
Tureen permissions and scopes. Read `gaps` first and tell the user which
features cannot be ported before you change code.

### 2. Write the configuration and the shims

`--write` creates `tureen.json`, `tureen-shim/` and the reports, and refuses
to replace any of them. With a Vite config at the project root it wraps the
exported config in `withTureenShim`: every `@tauri-apps/*` import, including
imports in dependencies, resolves to a TypeScript shim that keeps the Tauri
call shape. Do not rewrite the frontend imports. Without Vite, or if the
config cannot be patched, the report has a `manual` "bundler aliases" row:
add the aliases from `tureen-shim/vite.mjs` (`aliases`) to the bundler by
hand.

Check what the migrator could not translate:

- Capabilities. A `deny` without equivalent, a linked capability file or a
  remote window withholds **all** grants. Write the capabilities from
  `suggested`; see [mapping.md](references/mapping.md#permissions).
- `frontend.buildCommand` must end with
  `node tureen-shim/postbuild.mjs <dist>`. It moves inline scripts to files,
  because the Tureen CSP has no `'unsafe-inline'`, and copies `index.html` to
  each window route (`--route /settings/`).
- Window options that Tureen lacks (`decorations`, `transparent`,
  `minWidth`, ...) are `not-implemented` rows. Tell the user.
- Windows with `visible: false` get `"visible": false` in `tureen.json`
  and open hidden; `show()` and `hide()` call `window.show` and
  `window.hide`. Grant `window:modify` for their labels to the window that
  shows them. A hidden first window stays visible (`partial` row).

### 3. Run the unchanged frontend

`npm install && tureen dev`. The page should load. Calls of app commands
reject with "port the Rust command at ..." until step 4. Port first the
commands that the first page calls on load: they are the console errors of
`tureen logs --level error`. Fix console errors from
`tureen logs`. Explain each denial with
`tureen permissions explain <op> --args '<json>' --json` and grant the
narrowest permission and scope that allows it.

### 4. Commands

Each `#[tauri::command]` has an entry in `tureen-shim/commands.ts` with an
`<Name>Args` interface typed from the Rust parameters and `serde` types, and
a comment with the Rust signature and location. Port each body, in this
order of preference (see the top of this file): TypeScript over the SDK
modules, a declared process command, or a native operation from
`tureen migrate --stubs --module <name> --write`, which writes
`tureen-port/` and makes `commands.ts` call the operations. For C++ follow
[rust-to-cpp.md](references/rust-to-cpp.md).

Keep the keys the page sends: Tauri converts `snake_case` parameters to
`camelCase` unless the command uses `rename_all`. The `Args` interface
already does.

### 5. Events, plugins and native Rust

- The event shim replaces `/` with `.` in names. A native emitter must use
  the renamed name. Events emitted from Rust are `manual`: emit them from
  the page after the ported command, or from a custom host.
- Port each plugin with [mapping.md](references/mapping.md#plugins). Plugin
  calls made from Rust (fs, http, sql, store) are part of the command
  bodies.
- `manage`, `setup`, window events and background tasks: keep the state in a
  TypeScript module, or port them to a custom host.

### 6. Tests

1. Write tests in `tests/*.test.ts` with `@tureen/test`. Mock operations
   that the dev runtime does not have: `app.mock("<name>.saveNote", 1)`.
   Assert calls with `expect(app.ipc).toHaveCalled("<name>.saveNote")` and
   denials with `expect(app.permissions).toHaveNoDenials()`. See
   [docs/guides/testing.md](../../docs/guides/testing.md).
2. `tureen test --json`. On failure read
   `.tureen/evidence/<id>/summary.json` before changing code.
3. Drive the page with `tureen snapshot` and `tureen act`. A menu that
   does not open on `act click` may open on `act press --key Enter <ref>`.
4. With an MCP client, the same steps are the `tureen_project_doctor`,
   `tureen_dev_start`, `tureen_logs_query`, `tureen_permissions_explain`,
   `tureen_ui_snapshot` and `tureen_test_run` tools.

### 7. Check and report

`tureen migrate --from tauri <dir> --check --json` exits 0 when nothing is
pending. It lists `not-implemented` calls without failing. Then go through
the final checklist.

## Final checklist

Configuration:

- [ ] `tureen doctor --json` reports a valid manifest.
- [ ] `app.id`, `name` and `version` are right; the identifier is valid.
- [ ] Each Tauri window has a Tureen window with the same label; client
      routes are copied by `postbuild.mjs --route`.
- [ ] `security.csp` has no `'unsafe-inline'` and the built pages have no
      inline scripts left.
- [ ] `frontend` runs the dev server and the build; `tureen build` succeeds.
- [ ] Deep-link schemes and single instance are under `modules.deeplink`.

Frontend:

- [ ] The Vite config uses `withTureenShim`, or the bundler has the aliases.
- [ ] `tureen-shim/` matches this CLI's shims (`--check` lists differences).
- [ ] No `manual` row is left in `frontend`, `invokes` and `events`.
- [ ] Each `partial` row used by the app was read and accepted.
- [ ] `window.__TAURI__` is not used (`withGlobalTauri` has no equivalent).
- [ ] `convertFileSrc` calls use `loadFileSrc` from the core shim.

Commands and native code:

- [ ] No `notPorted(` is left in `tureen-shim/commands.ts`.
- [ ] Each ported command validates its arguments and keeps its result
      shape and error strings.
- [ ] State from `manage` lives in one place; `setup` work runs at start.
- [ ] Generated C++ handlers no longer return `E_UNSUPPORTED`, or the user
      knows the app needs a custom host.

Permissions:

- [ ] Every operation the app calls is allowed for the window that calls
      it, and nothing more. Each `deny` of Tauri is kept.
- [ ] Fs scopes are no wider than the Tauri scopes; no `$HOME/**`.
- [ ] HTTP and process scopes name each URL and command.
- [ ] `tureen test` shows no denials.

Platforms and gaps:

- [ ] Linux-only modules used by the app are listed for the user.
- [ ] Each `not-implemented` row is removed, worked around or reported
      with its `issue` title.
- [ ] The app was run with `tureen dev` on each target platform; do not
      claim behavioral equivalence otherwise.
- [ ] The user has the list of what is ported, what runs only with mocks
      and each gap.

Read [pitfalls.md](references/pitfalls.md) before finishing.
