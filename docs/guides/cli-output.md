# CLI output and errors

`tureen` writes two kinds of output. Human output is for people: it can use
colors, tables and progress lines, and it can change between versions.
Machine output (`--json`) is for scripts and coding agents: it has a stable
shape, no escape sequences and fields are only added within a minor
version. The rules are specified in
[DEVELOPER_EXPERIENCE](../../specs/product/DEVELOPER_EXPERIENCE.md#human-output).

## Help

```sh
tureen --help              # commands by area, global flags, examples, exit codes
tureen doctor --help       # options of one command, with examples
tureen help doctor         # the same
tureen help --json         # the catalog for agents
```

`tureen help --json` prints one JSON object with every command (`name`,
`group`, `summary`, `aliases`, `examples`), the global flags, the exit codes
and the error format. The output is the same on every run of a given
version, so an agent can cache it.

A mistyped command or option is a usage error (exit 2) whose fix names the
closest match:

```text
$ tureen doctr
error[E_USAGE]: unknown command "doctr"
  fix:   did you mean `tureen doctor`?
  docs:  https://github.com/Obed0101/tureen/blob/main/docs/guides/errors.md#e_usage
```

## Machine output

- `--json` makes a command print one JSON object on stdout, with `"ok"`
  first. Human messages, if any, go to stderr.
- `tureen dev --json` prints NDJSON: one event per line, ending in a
  `result` line.
- `--json` output never prompts, never has colors or cursor movement, and
  keeps field order stable.

## Errors

A failed command prints its error on stderr:

```text
error[E_NO_PROJECT]: no tureen.json in . or its parents
  fix:   run `tureen create <dir>` or pass --project
  docs:  https://github.com/Obed0101/tureen/blob/main/docs/guides/errors.md#e_no_project
```

With `--json`, the error is the only line on stdout:

```json
{"ok":false,"error":{"code":"E_USAGE","message":"unknown command \"doctr\"","fix":["did you mean `tureen doctor`?"],"hint":"did you mean `tureen doctor`?","docs":"https://github.com/Obed0101/tureen/blob/main/docs/guides/errors.md#e_usage","exit":2}}
```

| Field | Meaning |
|---|---|
| `code` | Stable error code; see the [error index](errors.md) |
| `message` | One line for people; do not parse it |
| `fix` | Suggested actions, possibly empty |
| `hint` | The first suggested action as one string, or `""` |
| `docs` | Link to the code's entry in the error index |
| `exit` | The process exit code |

Errors returned by a dev session or by the MCP server have the same `code`,
`message`, `hint` and `docs` fields.

## Exit codes

| Code | Name | Meaning |
|---:|---|---|
| 0 | ok | Success |
| 1 | failure | Generic failure (see the error code) |
| 2 | usage | Invalid flags or arguments |
| 3 | config | Configuration error (`tureen.json`, `tureen.lock`) |
| 4 | environment | Missing system dependency or unsupported OS |
| 5 | network | Network or download failure |
| 6 | verification | Signature or hash verification failure |
| 7 | permission | Permission denied (role or capability) |
| 8 | confirmation | Confirmation required in non-interactive mode |
| 9 | unavailable | Device, session, worker or artifact unavailable |
| 10 | tests | Test failures |
| 130 | interrupted | Interrupted (SIGINT); **not implemented**: commands do not return 130 yet |

## Colors and terminals

Human output uses ANSI colors only when all of these hold:

- the stream is a terminal;
- `TERM` is not `dumb`;
- `NO_COLOR` is unset or empty.

`--color always` forces colors (for example through `less -R`);
`--color never` and `--no-color` turn them off. Progress lines and the
`tureen dev` status view also need a terminal and a `TERM` other than
`dumb`; `NO_COLOR` keeps them but without colors. Output is ASCII apart from
the text of your project.

## Doctor

`tureen doctor` checks the project, the frontend toolchain, the dev runtime
and the system WebView, the display, dev sessions, the global store and
paired devices, and prints a table:

```text
tureen doctor (tureen 0.6.0)
+--------+----------+-----------------------------------------------+
| STATUS | CHECK    | DETAIL                                        |
+--------+----------+-----------------------------------------------+
| ok     | project  | com.example.myapp 0.1.0 at /path/to/my-app    |
| ok     | frontend | static files in web (no dev server)           |
| ok     | runtime  | tureen-dev-runtime 0.6.0 (...)                |
| ok     | webview  | WebKitGTK 2.44.0                              |
| ERROR  | display  | no DISPLAY or WAYLAND_DISPLAY: windows cannot |
|        |          | open                                          |
|        |          | fix: run in a desktop session or under Xvfb   |
+--------+----------+-----------------------------------------------+
4 ok, 0 warnings, 1 error (exit 4)
```

The store and devices rows appear only in CLI builds with the store and with
pairing. The exit code is 0 when no check is an error, otherwise the exit
code of the first error. `tureen doctor --json` returns the same checks
(`id`, `status`, `message`, `fix`), `healthy`, the CLI version and a
`summary` with the number of checks per status.

## Progress

`tureen build` prints numbered steps (`[1/4] frontend: ...`) on stderr.
Runtime downloads print one progress line on stderr that is updated in
place on a terminal and omitted otherwise. Neither appears with `--json`.

## The dev status view

On a terminal, `tureen dev` keeps a status block at the bottom of the screen
while log lines scroll above it:

```text
-- tureen dev s_8k2 ---------------------------------------
 app       My App (com.example.myapp 0.1.0)
 state     running   uptime 0:03:12
 runtime   0.6.0   mode static
 url       tureen://app
 windows   main
 reloads   4 ok, 0 failed   last: level 2 reload in 84 ms
 console   1 errors, 0 warnings   (tureen logs --level error)
 devices   local   clients 1
 Ctrl+C stops the session; --no-status prints plain logs
```

The block is erased when the session stops. `--no-status`, `--json`,
`TERM=dumb` or output to a file or pipe print plain log lines instead. The
view is part of the POSIX dev loop: Linux is **VERIFIED** by the `cli_ui`
test; macOS and Windows are **UNVERIFIED**.

## Non-interactive use

Commands do not prompt when stdin is not a terminal or with `--json`.
Running `tureen` without a command prints the help on stderr and exits 2.
Pairing confirmation is the exception: it still reads a line from stdin.
