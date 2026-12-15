# Native extension example: hello

A complete sidecar plugin and TypeScript page. The C++ sidecar uses the
header-only helper [`sdk/cpp/tureen_sidecar.hpp`](../../../sdk/cpp/tureen_sidecar.hpp)
and implements:

- `hello.greet`: a JSON call.
- `hello.repeat`: a result with an output stream (`ReadableStream`) and
  `hello.progress` events while the stream is live.
- `hello.reverse`: a whole request body reversed into a whole-result
  `bytes` value.
- `hello.upload`: a JS-to-native input stream (`ReadableStream`), consumed
  with sidecar credits and returning its byte count and checksum. Passing
  `partialBytes` demonstrates early close/partial consume.

The page's TypeScript (`web/main.ts`) imports the bindings generated from
`plugins/hello/ops/hello.json` by `tureen plugin generate hello`, and runs a
self-test that reports to `document.body.dataset.pluginSelftest`.

## Build and run

From this directory with a `tureen` CLI on `PATH` (or set `TUREEN` to its
path) and a C++17 compiler:

```sh
./build.sh
tureen dev
```

`build.sh` compiles the sidecar for `linux-x64`, writes `tureen.lock`, runs
`tureen plugin verify` and `tureen plugin generate hello`, and compiles
the TypeScript page into `web/dist/` with `tsc` (the committed `web/dist/`
files are used if `tsc` is unavailable). The sidecar target is Linux only
in this example; for macOS or Windows add your target to
`plugins/hello/tureen-plugin.json`, build the binary at that path and run
`tureen plugin lock` again.

To verify without a window:

```sh
tureen dev --detach --no-vite --json
tureen eval "document.body.dataset.pluginSelftest" --json
tureen inspect plugins --json
tureen inspect ipc --json
tureen session stop
```

The repository test `cli_plugin_example` runs this flow in WebKitGTK under
Xvfb and checks the generated bindings, stream, events, bytes result, M2
input streaming (including partial consume and `AbortSignal` cancellation),
inspector metadata and logs. The Windows hosted runner also builds this
example into a packaged app and runs its self-test on WebView2. See the
[native extensions guide](../../../docs/guides/native-extensions.md) for
the package and protocol reference.

## Files

| Path | Purpose |
|---|---|
| `tureen.json` | App manifest with the `hello` plugin and its permissions. |
| `plugins/hello/tureen-plugin.json` | Package manifest (ABI 1, ops path, target binary). |
| `plugins/hello/ops/hello.json` | Strict operation definitions, event schema and `body`/`bytes`/stream declarations. |
| `plugins/hello/sidecar/hello_sidecar.cpp` | Sidecar using `sdk/cpp/tureen_sidecar.hpp`. |
| `plugins/hello/js/index.ts`, `hello.md` | Generated TypeScript bindings and docs (checked against regeneration by the test). |
| `web/main.ts`, `web/dist/` | Typed page and its committed JavaScript build. |
| `build.sh` | Host build script for the sidecar, lock, bindings and page. |
