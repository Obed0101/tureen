# CLI reference

Generated from command usage strings in `cli/src/`. Run `tureen --help` for
the command groups and `tureen <command> --help` for options and defaults.
Use `tureen version --json` to identify your CLI. Build and store commands
need a distribution-enabled CLI. `store` aliases `cache`; `daemon status`
and `daemon stop` alias the corresponding session commands.

## act

```text
Usage: tureen act <action> [ref] [text] [options]

Actions: click, type, select, press, hover, focus, scroll, drag (--to <ref>).
Options: --gen <n> (generation of the ref), --window <label>, --json
```

## build

```text
Usage: tureen build [options] [--json]

Runs frontend.buildCommand, packs frontend.dist (or frontend.root) and packages the app with a
verified prebuilt runtime from the store. Nothing is compiled.

  --target <t>          linux-x64 (tar.gz), windows-x64 (zip), macos-arm64 (zipped .app);
                        default: <host target>
  --format <f>          Linux: tar.gz (default), deb, rpm, appimage; Windows: zip (default), nsis, msi (x64); macOS: app
  --out <dir>           default: <project>/release
  --profile <p>         runtime profile (default: the locked one, else minimal)
  --skip-frontend       do not run frontend.buildCommand
  --worker <wrk_id>     package on a paired worker (--sign requests worker-side signing)
  --sign-command <cmd>  run `sh -c '<cmd> "$1"'` on the staged executable (or .app) before
                        archiving; $TUREEN_SIGN_TARGET holds the target
  --offline             use the store only
  --origin <o>          where to download a missing runtime
```

## cache

```text
Usage: tureen cache <command> [--json]   (alias: tureen store)

  status                Size, runtimes, registered projects, reclaimable bytes
  gc                    Remove what no registered project uses
      --keep-latest <n> newest versions kept per target and flavor (default 1)
      --max-size <size> then drop unlocked versions until under this size
      --dry-run         report only
  verify                Re-hash every blob, re-check every signature
  import <dir>          Import signed runtimes from a directory (air-gapped installs)
  budget [size]         Show or set the size budget (default 1GiB)
```

## call

```text
Usage: tureen call <operation> [json-args] [--window <label>] [--json]

Calls a registry operation from the window, under its capabilities.
```

## clean

```text
Usage: tureen clean [--project <dir>] [--json]

Removes the project's .tureen/ directory (build staging). The store and dist/ are not touched.
```

## create

```text
Usage: tureen create <dir> [--template vanilla|vite] [--name <name>] [--id <app id>] [--json]

vanilla: static files in web/, no Node.js needed.
vite:    Vite project; run `npm install` before `tureen dev`.
```

## dev

```text
Usage: tureen dev [options]

Starts a dev session: the dev runtime with the project's windows, live
reload (levels 1-3) and the control socket used by `tureen snapshot`,
`tureen act`, `tureen logs` and `tureen mcp serve`.

Options:
  --project <dir>  project root (default: nearest tureen.json)
  --detach         run in the background; print the session and exit
  --no-vite        serve frontend.root from disk even if Vite is installed
  --json           NDJSON events on stdout
  --verbose        print every console message
```

## doctor

```text
Usage: tureen doctor [--project <dir>] [--json]

Checks the environment and the project.
```

## eval

```text
Usage: tureen eval <expression> [--window <label>] [--json]
```

## info

```text
Usage: tureen info [--project <dir>] [--json]
```

## inspect

```text
Usage: tureen inspect [sessions|elements|console|ipc|permissions|updates|events|storage|performance]
  [--window label] [--level level] [--since cursor] [--limit n] [--session id] [--json]
Without a panel, prints a private URL to open in your browser. Do not share it.
```

## logs

```text
Usage: tureen logs [--since <cursor>] [--level error|warn|info|debug] [--source console|runtime|vite]
                   [--limit <n>] [--follow] [--json]
```

## mcp

```text
Usage: tureen mcp serve --stdio

Runs a Model Context Protocol server on stdin/stdout.
```

## permissions

```text
Usage:
  tureen permissions list [--config <tureen.json>] [--json]
  tureen permissions explain <operation> [options]

Options for explain:
  --config <file>     tureen.json to read (default: ./tureen.json)
  --window <label>    calling window (default: main)
  --origin <origin>   calling origin (default: tureen://app)
  --platform <name>   linux, windows, macos, android or ios (default: this host)
  --args <json>       call arguments, checked against the operation's schema
  --var NAME=VALUE    scope variable, for example --var APPDATA=/data/app
                      (default: this user's directories for the app id)
  --json              print the decision as JSON

Exit codes: 0 allowed, 1 denied or invalid arguments, 2 usage error, 3 configuration error.
```

## reload

```text
Usage: tureen reload [--level 2|3] [--json]
```

## runtime

```text
Usage: tureen runtime <command> [--json]

  list                  Runtimes in the store
  fetch                 Download and verify a runtime into the store; inside a project,
                        record it in tureen.lock and register the project
      --version <v>     default: the locked version, else this CLI's version
      --target <t>      default: <host target>
      --profile <p>     default: minimal
      --flavor <f>      release, dev or all (default: all for this host, release otherwise)
      --origin <o>      https:// URL or directory (default: $TUREEN_RELEASE_ORIGIN)
      --offline         use the store only
      --no-lock         do not touch tureen.lock
  verify                Same as `tureen cache verify`
```

## screenshot

```text
Usage: tureen screenshot [--window <label>] [--out <file.png>] [--json]
```

## session

```text
Usage: tureen session list [--json]
       tureen session stop [<id>] [--json]
       tureen session info [<id>] [--json]
       tureen session lock|unlock [<id>] [--json]
`tureen daemon status|stop` are aliases of `session list|stop`.
```

## snapshot

```text
Usage: tureen snapshot [--window <label>] [--find <text>] [--depth <n>] [--json]

Prints the accessibility tree of a window with element refs (e1, e2, ...)
for `tureen act`. Refs are valid for the printed generation.
```

## updates

```text
Usage: tureen updates [--since <seq>] [--json]
```
