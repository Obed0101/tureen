# CLI reference

Generated from command usage strings and examples in `cli/src/`. Run
`tureen --help` for the command groups and `tureen <command> --help` for
options, defaults and examples. Agents can read the same catalog with
`tureen help --json`; [CLI output and errors](cli-output.md) covers
`--json`, colors, exit codes and error codes.
Use `tureen version --json` to identify your CLI. Build and store commands
need a distribution-enabled CLI. `store` aliases `cache`; `daemon status`
and `daemon stop` alias the corresponding session commands.

## act

```text
Usage: tureen act <action> [ref] [text] [options]

Actions: click, type, select, press, hover, focus, scroll, drag (--to <ref>).
Options: --gen <n> (generation of the ref), --window <label>, --json

Examples:
  tureen act click e5 --json
  tureen act type e3 "Ada"
```

## build

```text
Usage: tureen build [options] [--json]

Runs frontend.buildCommand, packs frontend.dist (or frontend.root) and packages the app with a
verified prebuilt runtime from the store. Nothing is compiled.

  --target <t>          linux-x64 (tar.gz), windows-x64 (zip), macos-arm64 or macos-x64
                        (zipped .app or .dmg); default: <host target>
  --format <f>          Linux: tar.gz (default), deb, rpm, appimage; Windows: zip (default), nsis, msi (x64);
                        macOS: app (default, a zipped .app), dmg (needs hdiutil on a macOS host)
  --out <dir>           default: <project>/release
  --profile <p>         runtime profile (default: the locked one, else minimal)
  --skip-frontend       do not run frontend.buildCommand
  --worker <wrk_id>     package on a paired worker (--sign requests worker-side signing)
  --sign-command <cmd>  run `sh -c '<cmd> "$1"'` (Windows: `cmd /c <cmd> "<path>"`) on the
                        staged executable (or .app) before archiving; $TUREEN_SIGN_TARGET
                        holds the target
  --codesign <identity> macOS only: sign nested Mach-O files and bundles, then the .app with
                        hardened runtime and a timestamp (never --deep)
  --notarize <profile>  macOS only: requires --codesign; notarytool --keychain-profile <profile>,
                        then staple the .dmg or zipped .app
  --offline             use the store only
  --origin <o>          where to download a missing runtime

Examples:
  tureen build
  tureen build --format deb --json
  tureen build --target macos-arm64 --format dmg --codesign "Developer ID Application: Example"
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

Examples:
  tureen cache status --json
  tureen cache gc --dry-run
```

## call

```text
Usage: tureen call <operation> [json-args] [--window <label>] [--json]

Calls a registry operation from the window, under its capabilities.

Examples:
  tureen call window.setTitle '{"title":"x"}' --json
```

## clean

```text
Usage: tureen clean [--project <dir>] [--json]

Removes the project's .tureen/ directory (build staging). The store and dist/ are not touched.

Examples:
  tureen clean
```

## create

```text
Usage: tureen create <dir> [--template vanilla|vite] [--name <name>] [--id <app id>] [--json]

vanilla: static files in web/, no Node.js needed.
vite:    Vite project; run `npm install` before `tureen dev`.

Examples:
  tureen create my-app
  tureen create my-app --template vite --id com.example.myapp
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
  --no-status      no live status view (shown when stdout and stderr are terminals)

Examples:
  tureen dev
  tureen dev --detach --json
```

## doctor

```text
Usage: tureen doctor [--project <dir>] [--json]

Checks the project, bundle paths, frontend toolchain, dev runtime and WebView, display,
sessions, store and paired devices. Prints a table with a fix for each problem.
Exit 0 when there are no errors (warnings allowed); otherwise the exit code of the
first error (3 configuration, 4 environment). --json adds a summary and the checks.

Examples:
  tureen doctor
  tureen doctor --json
```

## eval

```text
Usage: tureen eval <expression> [--window <label>] [--json]

Examples:
  tureen eval "document.title" --json
```

## info

```text
Usage: tureen info [--project <dir>] [--json]

Examples:
  tureen info --json
```

## inspect

```text
Usage: tureen inspect [sessions|elements|console|ipc|permissions|updates|events|plugins|storage|performance]
  [--window label] [--level level] [--since cursor] [--limit n] [--session id] [--json]
Without a panel, prints a private URL to open in your browser. Do not share it.

Examples:
  tureen inspect console --level error --json
```

## logs

```text
Usage: tureen logs [--since <cursor>] [--level error|warn|info|debug] [--source console|runtime|vite|plugin]
                   [--limit <n>] [--follow] [--json]

Examples:
  tureen logs --level error --json
  tureen logs --follow
```

## mcp

```text
Usage: tureen mcp serve --stdio

Runs a Model Context Protocol server on stdin/stdout.

Examples:
  tureen mcp serve --stdio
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

Examples:
  tureen permissions list
  tureen permissions explain window.setTitle --window main --args '{"title":"x"}'
```

## plugin

```text
Usage:
  tureen plugin lock [<name>] [--project <dir>] [--json]
  tureen plugin verify [<name>] [--project <dir>] [--json]
  tureen plugin list [--project <dir>] [--json]
  tureen plugin generate <name> [--out <dir>] [--api <specifier>] [--project <dir>] [--json]

Plugins are local packages under tureen.json `plugins` (tureen-plugin.json + ops/<name>.json +
prebuilt/<target>/ binaries). `lock` validates them and writes tureen.lock version 2 with
BLAKE3 hashes; `verify` checks the lock without writing; `generate` writes TypeScript
bindings (js/index.ts) and docs (<name>.md).

Examples:
  tureen plugin lock
  tureen plugin verify --json
  tureen plugin generate media
```

## publish

```text
Usage: tureen publish <artifact> --key <minisign secret key> [options] [--json]

Makes a signed update from a `tureen build` artifact (tar.gz, zip or zipped .app) or from
an extracted package directory, for apps that use modules.updater. Upload the output
directory to the location of modules.updater.endpoint.

  --key <file>        minisign secret key (minisign asks for its password, if any)
  --out <dir>         output directory (default: updates/ next to the artifact)
  --notes <text>      release notes shown by updater.check
  --target <t>        target when the artifact name does not say it
  --minisign <path>   minisign executable (default: minisign on PATH)
  --no-sign           write the manifest only; sign <manifest> with minisign yourself

Examples:
  tureen publish release/my-app-1.1.0-linux-x64.tar.gz --key updates.key
  tureen publish release/my-app-1.1.0-windows-x64.zip --key updates.key --out site --json
```

## reload

```text
Usage: tureen reload [--level 2|3] [--json]

Examples:
  tureen reload --level 3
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

Examples:
  tureen runtime fetch --flavor dev
```

## screenshot

```text
Usage: tureen screenshot [--window <label>] [--out <file.png>] [--json]

Examples:
  tureen screenshot --out shot.png
```

## session

```text
Usage: tureen session list [--json]
       tureen session stop [<id>] [--json]
       tureen session info [<id>] [--json]
       tureen session lock|unlock [<id>] [--json]
`tureen daemon status|stop` are aliases of `session list|stop`.

Examples:
  tureen session list --json
  tureen session stop
```

## snapshot

```text
Usage: tureen snapshot [--window <label>] [--find <text>] [--depth <n>] [--json]

Prints the accessibility tree of a window with element refs (e1, e2, ...)
for `tureen act`. Refs are valid for the printed generation.

Examples:
  tureen snapshot --find Save --json
```

## updates

```text
Usage: tureen updates [--since <seq>] [--json]

Examples:
  tureen updates --json
```
