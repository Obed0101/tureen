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

### 1. Inventory

```sh
tureen migrate --from tauri <dir> --report --json > port-report.json
```

The report is read-only. It lists each item with a `status`:

| Status | Meaning |
| --- | --- |
| `mapped` | Same behavior in Tureen; the migrator can rewrite it. |
| `partial` | A Tureen module covers it with a different shape or fewer options. Read `note`. |
| `manual` | Needs a port decision (commands, native Rust, app permissions). |
| `not-implemented` | No Tureen equivalent. Listed again in `gaps`. |
| `n.a.` | Not needed in Tureen. |

Sections: `commands` (with parameters, injected types and result schemas),
`invokes` (frontend calls and the operation they map to), `events`,
`plugins` (from Cargo.toml, Rust and imports), `capabilities` with
`suggested.permissions` and `suggested.scopes`, `frontend` imports, `native`
Rust (state, setup hooks, `std::fs`, `Command`, URI schemes), `gaps` and
`findings`. Read `gaps` first and tell the user which features cannot be
ported before you change code.

`--module <name>` sets the operation prefix (default: the Cargo package name
reduced to `[a-z0-9]`, or `backend`). Choose it once; it appears in every
operation name.

### 2. Configuration and imports

```sh
tureen migrate --from tauri <dir>            # preview: JSON, report, diff
tureen migrate --from tauri <dir> --write    # apply
```

This writes `tureen.json` (app, windows, CSP, dev URL, safe capabilities),
`migration-report.json` and `migration-report.md`, and rewrites imports that
have a safe mapping (event `listen`/`emit`, clipboard text, `openUrl`, app
directories, app name and version, `exit`, message dialogs, notifications,
log functions). Other imports stay and are listed in the report.

If any capability input cannot be translated, **all** generated grants are
withheld. Write the capabilities yourself from `suggested` in the report;
see [mapping.md](references/mapping.md#permissions).

### 3. Commands

Decide the port of each command (see above). If any command will become a
native operation, or to get typed wrappers, run:

```sh
tureen migrate --from tauri <dir> --stubs --module <name> --write
```

It adds `tureen-port/ops/<name>.json`, `tureen-port/native/<name>_ops.cpp`
and `tureen-port/src/<name>.ts`, and renames literal `invoke("save_note")`
calls to `invoke("<name>.saveNote")` where the file can be rewritten safely.
It refuses to run if `tureen-port/` exists. Each C++ handler fails with
`E_UNSUPPORTED` until you port its body.

For a TypeScript port, implement the function in `src/` with the same name
and parameters as the wrapper in `tureen-port/src/<name>.ts`, change the
callers, and delete the wrapper. For C++ follow
[rust-to-cpp.md](references/rust-to-cpp.md).

### 4. Events, plugins and native Rust

- Rename events whose names contain `/` or spaces. Tureen event names allow
  letters, digits and `_ . : -`.
- `listen` needs no permission; `event.emit` needs `event:emit` and an event
  scope listing the names.
- Port each plugin with [mapping.md](references/mapping.md#plugins).
- Port `manage`, `setup`, `std::fs`, `Command::new` and HTTP clients with the
  rows of the `native` section.

### 5. Test loop

1. `tureen doctor --json` until the manifest is valid.
2. `tureen dev` and open the app. Fix console errors from `tureen logs`.
3. Explain each denial with
   `tureen permissions explain <op> --args '<json>' --json` and grant the
   narrowest permission and scope that allows it.
4. Write tests in `tests/*.test.ts` with `@tureen/test`. Mock app operations
   that the dev runtime does not have:
   `app.mock("<name>.saveNote", 1)` returns `1` as the result. Assert calls with
   `expect(app.ipc).toHaveCalled("<name>.saveNote")` and denials with
   `expect(app.permissions).toHaveNoDenials()`. See
   [docs/guides/testing.md](../../docs/guides/testing.md).
5. `tureen test --json`. On failure read
   `.tureen/evidence/<id>/summary.json` before changing code.
6. With an MCP client, the same steps are the `tureen_project_doctor`,
   `tureen_dev_start`, `tureen_logs_query`, `tureen_permissions_explain`,
   `tureen_ui_snapshot` and `tureen_test_run` tools.

### 6. Verify and report

- `tureen migrate --from tauri <dir> --report` again: every `invoke` must
  map to a Tureen operation or a local function.
- No `@tauri-apps/*` import remains: `grep -rn "@tauri-apps" src`.
- Every operation the app calls is allowed for the window that calls it,
  and nothing more.
- Tell the user what is ported, what runs only with mocks, and each gap
  with its `not-implemented` note. Do not claim behavioral equivalence
  without running the app on each target platform.

Read [pitfalls.md](references/pitfalls.md) before finishing.
