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
| Named `readText` from `@tauri-apps/plugin-clipboard-manager` | Local function calling `clipboard.readText()` from the SDK root |
| Other plugin imports, capability sets, complex scopes, build hooks | Manual review; no implicit wildcard permission or shell command |

The importer looks for `src-tauri/tauri.conf.json` or a root
`tauri.conf.json` and adjacent `capabilities/*.json`. Unresolved ACL inputs
withhold **all** generated grants: a skipped deny can affect other files.
Even if a clipboard import is translated, Tureen's clipboard read permission
covers more than plain text. Decide whether to grant it. Review configuration
overlays, inline capabilities, custom Rust commands and plugin registration.

Only leading single-name, semicolon-terminated static imports are candidates
for rewriting. Mixed, namespace, dynamic and aliased imports may require a
manual port. The command does not change dependency manifests. Add the
[SDK](../../sdk/api/package.json) to your frontend and check types after porting.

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
