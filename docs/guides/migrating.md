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

## Tauri mappings

| Tauri input | Tureen result |
| --- | --- |
| `identifier`, `productName`, `version` | `app.id`, `app.name`, `app.version` |
| `app.windows` | Label, title, width, height and local URL; no external navigation grant |
| String CSP, loopback dev URL, relative frontend distribution directory | `security.csp`, `frontend.devUrl`, `frontend.dist` |
| JSON capability identifier and explicit window labels | Capability ID and window selector |
| `core:window:allow-close` on one literal window | `window:close` with the same label as target scope |
| `process:allow-exit` | `app:exit` |
| `opener:allow-open-url` with explicit simple literal HTTPS URL objects | `shell:open` restricted to those exact URLs |
| Named `invoke` from `@tauri-apps/api/core` | Tureen dispatcher import; backend command names and signatures still need porting |
| Named imports listed under [import rewriting](#import-rewriting) | Local functions over `@tureen/api` with the Tauri call shape |
| Other plugin imports, capability sets, complex scopes, build hooks | Manual review; no implicit wildcard permission or shell command |

The importer looks for `src-tauri/tauri.conf.json` or a root
`tauri.conf.json` and adjacent `capabilities/*.json`. Unresolved ACL inputs
withhold **all** generated grants: a skipped deny can affect other files.
Even if a clipboard import is translated, Tureen's clipboard read permission
covers more than plain text. Decide whether to grant it. Review configuration
overlays, inline capabilities, custom Rust commands and plugin registration.

### Import rewriting

Only leading, semicolon-terminated static imports of named bindings are
candidates, and only when every name in the declaration has a mapping:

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

The declaration becomes an import of SDK namespaces under unique aliases,
followed by local functions with the Tauri names. TypeScript files get typed
parameters. Each function needs the permission named in the report. Mixed,
namespace, dynamic and aliased imports, and declarations with any unmapped
name, stay as they are. The command does not change dependency manifests.
Add the [SDK](../../sdk/api/package.json) to your frontend and check types
after porting.

## Port report and operation stubs

```sh
tureen migrate --from tauri ./notes --report --json
tureen migrate --from tauri ./notes --stubs --module notes
tureen migrate --from tauri ./notes --stubs --module notes --write
```

`--report` is read-only and cannot be combined with `--write` or
`--stubs`. It scans the Rust sources under `src-tauri/src`, `Cargo.toml`,
the capability files and the frontend, and returns one entry per command,
`invoke` call, event, plugin, capability permission, frontend import and
native Rust construct. Each entry has a `status`: `mapped`, `partial`,
`manual`, `not-implemented` or `n.a.`, with a Tureen target and a note.
`gaps` repeats the `not-implemented` entries; `suggested` lists the Tureen
permissions and scopes that correspond to the capability files. Without
`--json` the same report is printed as text.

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
module. With `--stubs`, literal `invoke("<command>")` calls are renamed to
the operation in files that the lexer can rewrite safely. The command
refuses to write if `tureen-port` exists.

**Not implemented:** the prebuilt runtime cannot load the generated C++.
Plugin discovery and loading are not implemented
([ADR 0011](../../specs/decisions/0011-plugin-c-abi-v1.md)). The handlers run
only in a custom host built from the runtime sources, with the definitions
copied to `runtime/ops` and regenerated. Port commands to TypeScript over the
SDK modules, or to a declared process command, where you can. In `tureen dev`
and `tureen test`, mock the operations with `app.mock`.

The Rust scan is lexical. Struct field types, commands generated by macros,
Rust outside `src-tauri/src` and TOML capability files are reported for
manual review. **VERIFIED** on the synthetic fixture in
`runtime/tests/cli/migration/tauri-port` by `runtime/tests/cli/migrate_port.py`,
which also checks the generated definitions with `tureen-opgen` and compiles
the generated C++. **UNVERIFIED** on other projects.

## Agent skill

The repository includes an [Agent Skill](../../skills/tureen-port-from-tauri/SKILL.md)
that guides a coding agent through a port: inventory, configuration,
commands, events, plugins, the test loop and the final checks. Its
references hold the [mapping tables](../../skills/tureen-port-from-tauri/references/mapping.md),
[Rust to C++ equivalents](../../skills/tureen-port-from-tauri/references/rust-to-cpp.md)
and [pitfalls](../../skills/tureen-port-from-tauri/references/pitfalls.md).

To install it, copy the `skills/tureen-port-from-tauri` directory into the
skills directory of your agent. For Claude Code that is
`.claude/skills/` in the project to port, or `~/.claude/skills/` for all
projects:

```sh
mkdir -p .claude/skills
cp -R <tureen-checkout>/skills/tureen-port-from-tauri .claude/skills/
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
