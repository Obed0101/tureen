# Developer Experience and CLI

Status: **Draft** (Phase 0). Covers the first-run experience, daily loop and
the complete CLI contract. Command names are proposals; the JSON contract is
normative once Phase 2 starts.

## First run

```sh
npm create tureen@latest my-app      # or: pnpm/yarn/bun create tureen
cd my-app
npm install
npx tureen dev                       # opens a native window with Vite HMR
```

What happens on the first `tureen dev`:

1. The CLI (an npm package with a prebuilt binary per platform) resolves the
   runtime version from `tureen.lock`.
2. If the runtime is not in the global store, it is downloaded once,
   signature-checked and hash-verified
   ([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#download-and-verification)).
3. Vite starts on loopback; the dev runtime opens a window pointing at it.
4. The terminal shows the window, the Vite URL, and a QR code for pairing a
   device (only if `--devices` or `--qr` is passed; nothing listens on the LAN
   by default).

Target: a new project shows its first window in **under 60 s** on a clean
machine with a typical connection, of which the runtime download is the
dominant part; **under 5 s** when the runtime is already in the store.

## Daily loop

| Task | Command | Notes |
|---|---|---|
| Develop locally | `tureen dev` | Level 1–3 updates without restarting the process |
| Develop on devices | `tureen dev --devices pixel,ipad` | Paired devices only |
| Check environment | `tureen doctor` | WebView versions, store size, config lint |
| Run tests | `tureen test` | Evidence bundle on failure |
| Build | `tureen build --target macos-arm64 --format dmg` | No compiler unless native plugins need one |
| Inspect | `tureen inspect` | Opens the inspector UI on loopback |

## Error messages

Every error has a stable code, one-line summary, cause, fix and link:

```text
error[E_RUNTIME_SIGNATURE]: runtime 0.3.1 (linux-x64, standard) failed signature verification
  cause: manifest signed by key 7F3A… which is not in the trusted key set
  fix:   run `tureen runtime fetch 0.3.1 --refresh` or check your mirror configuration
  docs:  https://tureen.dev/errors/E_RUNTIME_SIGNATURE
```

The same error in JSON:

```json
{"ok":false,"error":{"code":"E_RUNTIME_SIGNATURE","message":"runtime 0.3.1 (linux-x64, standard) failed signature verification","cause":"…","fix":["tureen runtime fetch 0.3.1 --refresh"],"docs":"https://tureen.dev/errors/E_RUNTIME_SIGNATURE"}}
```

Implemented fields of a JSON error: `code`, `message`, `fix` (array, may be
empty), `hint` (the first fix as one string, or `""`), `docs` (a link to the
code's section of the [error index](../../docs/guides/errors.md)) and `exit`
(the process exit code). Errors without a fix of their own get a generic
fix for their code when there is one; usage errors always name
`tureen <command> --help`. Until a documentation site exists, `docs` points
to the error index in the repository. `cause` is **not implemented**.

Unknown commands and unknown options are usage errors (exit 2) whose fix
names the closest command or option ("did you mean"), when one is within a
small edit distance.

## CLI

### Design rules

1. One binary, `tureen`. Subcommands are nouns or verbs grouped by area.
2. Every command accepts `--json`. Output is a single JSON object on stdout;
   human logs go to stderr.
3. Long-running commands accept `--json` and emit **NDJSON** events, one per
   line, each with `type`, `ts`, and a payload; the last line is a `result`.
4. Non-interactive by default when stdout is not a TTY or `--json` is set:
   no prompts; anything requiring confirmation fails with
   `E_CONFIRMATION_REQUIRED` unless `--yes` is given and the role allows it.
5. Deterministic exit codes (below).
6. Stable machine output: fields are only added within a minor version;
   removals require a major version. `tureen schema cli` prints the JSON
   Schema of every command's input and output.
7. Generated from the operation registry, like the SDK and MCP tools
   ([ARCHITECTURE](../core/ARCHITECTURE.md#operation-registry-one-source-of-truth)).

### Global flags

| Flag | Meaning |
|---|---|
| `--json` | Machine output (JSON or NDJSON) |
| `--project <dir>` | Project root (default: nearest `tureen.json`) |
| `--device <id>` / `--devices <ids>` / `--all` | Target device(s) |
| `--session <id>` | Attach to an existing dev session |
| `--yes` | Confirm destructive operations (subject to roles) |
| `--offline` | Never access the network |
| `--agent <name>` | Label the client as an agent in audit logs and overlays |
| `--quiet` / `--verbose` | Human output verbosity |
| `--color auto\|always\|never` | Colors in human output |
| `--no-color` | Same as `--color never` |

### Command reference

| Area | Command | Purpose | Pri |
|---|---|---|---|
| Project | `tureen create [dir]` | Scaffold (same as `npm create tureen`) | P0 |
| | `tureen dev` | Start dev session | P0 |
| | `tureen build` | Package for a target and format | P0 |
| | `tureen run` | Run a built app locally | P0 |
| | `tureen doctor` | Diagnose environment and project | P0 |
| | `tureen migrate --from tauri\|electron` | Migration report, `--write` to apply, `--report` inventory, `--stubs` operation skeletons | P1 |
| | `tureen add <module\|plugin>` / `tureen remove` | Manage modules and plugins | P1 |
| | `tureen info` | Project, runtime, store and session summary | P0 |
| Runtime and store | `tureen runtime list\|fetch\|verify` | Manage runtimes | P0 |
| | `tureen store status\|gc\|budget` | Store size, GC, budget | P0 |
| Devices | `tureen devices` | List known and discoverable devices | P1 |
| | `tureen pair [--qr\|--code]` / `tureen unpair <id>` | Pairing | P1 |
| | `tureen install --device <id>` | Install a dev or release build | P1 |
| | `tureen launch\|stop --device <id>` | App lifecycle on a device | P1 |
| | `tureen logs --device <id> [--follow]` | Logs (app, console, IPC) | P0 |
| Workers | `tureen workers list\|add\|remove\|status` | Build workers | P1 |
| Inspection and automation | `tureen inspect` | Inspector UI | P1 |
| | `tureen snapshot` | Accessibility/DOM snapshot with refs | P0 |
| | `tureen screenshot` | Screenshot of a window or device | P0 |
| | `tureen act <action> <target>` | click, type, press, scroll, select by ref/selector | P0 |
| | `tureen eval <expr>` | Evaluate JS in a window (dev only, `interact` role) | P1 |
| | `tureen call <operation> <json>` | Invoke a registry operation directly | P1 |
| Testing | `tureen test` | Run tests with evidence | P1 |
| | `tureen record` / `tureen replay` | Session recording | P2 |
| | `tureen checkpoint save\|restore\|list` | App state checkpoints | P2 |
| Agents | `tureen mcp serve --stdio` | MCP server | P0 |
| | `tureen mcp serve --http 127.0.0.1:0` | Streamable HTTP on loopback with token | P1 |
| | `tureen schema cli\|ops\|config` | JSON Schemas | P0 |
| Security | `tureen audit` | View security audit log | P1 |
| | `tureen permissions explain <op>` | Why an operation would be allowed or denied | P0 |
| Release | `tureen sign` / `tureen notarize` | Signing (often on a worker) | P1 |
| | `tureen sbom` | Generate SBOM | P1 |

### Exit codes

| Code | Meaning |
|---:|---|
| 0 | Success |
| 1 | Generic failure (see error code) |
| 2 | Usage error (invalid flags or arguments) |
| 3 | Configuration error (`tureen.json`, lockfile) |
| 4 | Environment error (missing system dependency, unsupported OS) |
| 5 | Network or download failure |
| 6 | Verification failure (signature, hash) |
| 7 | Permission denied (role or capability) |
| 8 | Confirmation required in non-interactive mode |
| 9 | Device, worker or required artifact unavailable (for example a runtime missing from the store with `--offline`) |
| 10 | Test failures |
| 130 | Interrupted (SIGINT) |

### Human output

Human output is for people and may change between versions; agents use
`--json`. The CLI keeps it readable on any terminal and safe in pipes and
logs:

- **Colors** only when the stream is a terminal, `TERM` is not `dumb` and
  `NO_COLOR` is unset or empty, or with `--color always`. `--color never`
  and `--no-color` turn them off. `--json` output never has escape
  sequences.
- **Cursor movement** (progress lines, the `tureen dev` status view) only on
  a terminal with `TERM` other than `dumb`, and never with `--json`.
  `NO_COLOR` keeps the movement but drops the colors.
- **Help**: `tureen --help` groups commands by area and lists global flags,
  examples and exit codes. `tureen <command> --help` and
  `tureen help <command>` add examples. `tureen help --json` prints the
  catalog of commands, aliases, examples, global flags and exit codes for
  agents; the output is deterministic for a given version.
- **`tureen doctor`** prints an ASCII table (status, check, detail) with a
  `fix:` row under each warning or error, and a summary line with the exit
  code. Checks: project, dev runtime, WebView (from the runtime's
  `--probe`), display, sessions, the global store (in builds with the store)
  and paired devices (in builds with pairing). `--json` has the same checks
  and a `summary` with counts per status. Exit 0 when no check is an error;
  otherwise the exit code of the first error.
- **Progress**: `tureen build` prints numbered steps on stderr. Store
  downloads print one progress line on stderr that is rewritten in place on
  a terminal and omitted elsewhere.
- **`tureen dev`** on a terminal keeps a status block at the bottom of the
  screen while log lines scroll above it: app, state and uptime, runtime
  version, mode, URL, ready windows, live updates (applied, failed, last),
  console errors and warnings, devices and clients. `--no-status`, `--json`,
  `TERM=dumb` or a stdout that is not a terminal print plain log lines.
- **Non-interactive**: no command prompts when stdin is not a terminal or
  with `--json`, except pairing confirmation (see the implementation
  status). Running `tureen` without a command prints the help on stderr and
  exits 2.

### NDJSON event example

```json
{"type":"session","ts":"2026-12-08T10:00:00.000Z","session":"s_8k2","project":"my-app"}
{"type":"device-connected","ts":"…","device":"pixel-8","platform":"android"}
{"type":"update","ts":"…","level":1,"reason":"css","files":["src/app.css"],"devices":{"local":{"ms":84},"pixel-8":{"ms":412}}}
{"type":"console","ts":"…","device":"pixel-8","level":"error","message":"…","source":"src/main.ts:12:5"}
{"type":"result","ts":"…","ok":true}
```

### Daemon

- Started on demand by the first command that needs shared state (dev
  sessions, device connections, workers) and stopped after 10 minutes idle.
- Listens only on a user-only Unix socket or named pipe.
- `tureen daemon status|stop` for control; commands work without the daemon
  where they do not need shared state.

### Implementation status (Phase 4)

The `tureen` CLI is a C++17 executable
([ADR 0005](../decisions/0005-cli-language.md)) built with the runtime
([results](../../runtime/RESULTS.md#phase-4)). Implemented commands:
`create` (templates `vanilla` and `vite`), `dev`, `info`, `doctor`, `logs`,
`updates`, `reload`, `snapshot`, `act`, `screenshot`, `eval`, `call`,
`session list|stop|info` (alias `daemon status|stop`), `mcp serve --stdio`,
`permissions list|explain` and `version`.

- Every command accepts `--json`; errors use the format above and the exit
  codes in the table. `tureen dev --json` writes NDJSON events ending in a
  `result` line.
- **Daemon**: each `tureen dev` process is the daemon of one session. Its
  Unix socket and a description file live in `$XDG_RUNTIME_DIR/tureen`
  (or `$TMPDIR/tureen-<uid>`), which must be owned by the user with mode
  0700. On Windows it listens on a named pipe that only the user can open
  and the description file lives in `%LOCALAPPDATA%\tureen\sessions`
  ([IPC](../core/IPC.md#local-dev-transport)). The dev runtime connects to the socket and authenticates with a
  random per-session token. `--detach` runs the session in the background.
  A shared daemon that starts on demand and stops when idle is
  **not implemented**.
- **Not implemented yet**: global flags `--device`, `--yes`, `--offline`
  (it exists per command, see Phase 5 below) and `--agent`;
  `tureen schema`; generating commands from the operation registry;
  `npm create tureen` and the npm distribution.
- **Platforms**: Linux **VERIFIED**. macOS and Windows: `create`,
  `dev --detach`, `snapshot` and `session stop` pass on GitHub-hosted
  runners (**VERIFIED** there,
  [results](../../runtime/RESULTS.md#windows-dev-loop)); Windows lacks
  `screenshot`, state operations and `tureen test` (**not implemented**).

### Implementation status (CLI output)

The rules in [Human output](#human-output) and the error fields in
[Error messages](#error-messages) are implemented in the output layer of the
CLI (`cli/src/ui.*`, `cli/src/help.*`). The
[CLI output guide](../../docs/guides/cli-output.md) documents them for
users.

- Linux: **VERIFIED** by the `cli_ui` test (help, colors, `NO_COLOR`,
  `TERM=dumb`, suggestions, JSON errors, doctor table and JSON, error index,
  and the `tureen dev` status view under a pseudo-terminal) and the portable
  `cli_help_json`, `cli_did_you_mean`, `cli_unknown_option`,
  `cli_error_json` and `cli_doctor_table` tests.
- Windows and macOS: the portable tests run on CI. The `tureen dev` status
  view is part of the POSIX dev loop; on Windows it is **UNVERIFIED**.
- **Not implemented**: exit code 130 on SIGINT (`tureen dev` stops cleanly and
  exits 0; other commands exit with the signal's default status); `tureen schema cli`;
  `cause` in errors; `--quiet` and `--verbose`. The pairing confirmation
  still reads stdin without a terminal; changing it needs a security review
  ([SECURITY_MODEL](../security/SECURITY_MODEL.md)).

### Implementation status (Phase 5)

Phase 5 adds the store and packaging commands
([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#implementation-status-phase-5),
[results](../../runtime/RESULTS.md#phase-5)):

| Command | What it does |
|---|---|
| `tureen runtime list\|fetch\|verify` | Runtimes in the store; download and verify one (`--version`, `--target`, `--profile`, `--flavor release\|dev\|all`, `--origin`, `--offline`, `--no-lock`) |
| `tureen cache status\|gc\|verify\|import\|budget` (alias `tureen store`) | Store size and contents, GC (`--keep-latest`, `--max-size`, `--dry-run`), re-hash, air-gapped import from a directory, size budget |
| `tureen build` | Frontend build, asset pack, runtime from the store, one archive per OS (`--target`, `--out`, `--sign-command`, `--offline`, `--skip-frontend`) |
| `tureen clean` | Removes the project's `.tureen/` directory |

- `tureen dev` and `tureen doctor` find `tureen-dev-runtime` in this order:
  `TUREEN_DEV_RUNTIME`, next to the CLI, the store (the version locked in
  `tureen.lock`, else the newest), `PATH`.
- `tureen run` is **not implemented**: run the extracted archive instead.
- For additional `--format` values, host tools and platform restrictions,
  see [Building additional desktop formats](../core/RUNTIME_DISTRIBUTION.md#building-additional-desktop-formats).
- The store and `tureen build` are POSIX code. The Windows CLI returns
  `E_UNSUPPORTED` for them (**not implemented**).

### Implementation status (migration)

`tureen migrate --from tauri|electron <dir> [--write] [--json]` previews
or applies a conversion ([guide](../../docs/guides/migrating.md)). Two
flags speed up a Tauri port; both read local files only and never run
project code:

| Flag | Output |
|---|---|
| `--report` | Read-only inventory of a Tauri project instead of the preview. Items: `commands` (`#[tauri::command]` functions with their parameters, return type, registration in `generate_handler!` and frontend `invoke` callers), `events` (literal names emitted or listened to in Rust and in the frontend), `plugins` (from `Cargo.toml`, Rust code and `package.json`), `capabilities` (each permission with suggested Tureen permissions and scopes), `frontend` (each `@tauri-apps/*` import with its mapping), `native` (setup hooks, managed state, custom schemes, process and file APIs in Rust). Each item carries `status`: `mapped`, `partial`, `manual`, `not-implemented` or `n.a.`, a `tureen` target and a `note`. `gaps` lists the `not-implemented` and `n.a.` items; `summary` counts items per status. Not combinable with `--write` or `--stubs` |
| `--stubs [--module <name>]` | Adds generated files to the preview (and writes them with `--write`): `tureen-port/ops/<module>.json` (operation definitions in the [`runtime/ops`](../../runtime/ops/) format, one per command), `tureen-port/native/<module>_ops.cpp` (handlers for `Runtime::register_op` with the Rust signature as a comment and a `TODO` body that fails with `E_UNSUPPORTED`) and `tureen-port/src/<module>.ts` (typed `invoke` wrappers). Literal `invoke("<command>")` calls on a Tauri `invoke` binding are renamed to `<module>.<camelCaseCommand>` when the file is lexically unambiguous (no `/` token, template interpolation, lone CR, LS or PS) |

- `<module>` defaults to the `Cargo.toml` package name reduced to
  lowercase ASCII letters and digits; a built-in module name or an empty
  result becomes `backend`. `--module` must match `[a-z][a-z0-9]{0,31}`
  and must not name a built-in module.
- Parameter types map from Rust to the definition format: strings and
  paths to `string`, integers to `integer`, floats to `number`,
  `Option<T>` to an optional property, sequences to `array`, maps and
  unknown structs to `object`, `serde_json::Value` to `any`. Parameters
  injected by Tauri (`State`, `AppHandle`, `Window`, `WebviewWindow`,
  `Webview`, `Request`) are listed but not declared. Parameter names
  follow Tauri's default camelCase unless `rename_all = "snake_case"` is
  set. An `async` command or `#[tauri::command(async)]` becomes a
  blocking operation (task pool); a synchronous one runs on the main
  thread, as in Tauri.
- The preview rewrites more leading static imports (single or several
  names) into local shims over the SDK, with or without `--stubs`:
  `listen` and `emit` (event), `writeText` (clipboard), `openUrl`
  (opener), the nine directory functions of `path`, `getName` and
  `getVersion` (app), `exit` (process), `message`, `ask` and `confirm`
  (dialog), `sendNotification` (notification) and the five `log` levels.
  In `.ts`, `.tsx`, `.mts` and `.cts` files the shims carry types.
- **Not implemented**: loading the generated C++ in the prebuilt runtime.
  Native operations need a custom host build (as in
  [`runtime/apps`](../../runtime/apps/)); the plugin loader is not
  implemented ([ADR 0011](../decisions/0011-plugin-c-abi-v1.md)).
  Struct field types, macros that generate commands, Rust modules
  outside `src-tauri/src`, and TOML capability files are reported for
  manual review.

## Distribution of the CLI

| Channel | Package | Pri |
|---|---|---|
| npm | `tureen` with per-platform optional dependencies carrying the binary (pattern used by esbuild and others) | P0 |
| npm | `create-tureen` | P0 |
| Shell installer | `curl -fsSL https://tureen.dev/install.sh` with signature check | P1 |
| Homebrew | formula `tureen` | P1 |
| Scoop / winget | `tureen` | P1 |
| Cargo / others | not planned unless the CLI language makes it natural | P3 |

The CLI never requires global installation; `npx tureen` works with the
project-pinned version.

Implementation status: the shell installer, an npm wrapper that downloads
the verified binary, Homebrew, Scoop and winget recipes, plus `.deb`,
`.rpm`, AUR and Nix recipes, are in [packaging/](../../packaging/render.py).
Which of them are tested is recorded in
[installing](../../docs/guides/installing.md#status). The npm
optional-dependency packages and `create-tureen` are **not implemented**.

## Documentation

- Generated API reference from the registry, with examples tested in CI.
- Guides: first app, devices, testing with agents, security, migration.
- Error index at `/errors/<code>`.
- `llms.txt` and per-page Markdown for agent consumption.
