# Native extensions (sidecars)

Native extensions let an app call code written in any language that builds a
target executable. The extension is a **sidecar**: a separate process that
speaks a framed binary protocol over anonymous inherited pipes to the
prebuilt runtime. The app declares the package in `tureen.json`, pins its
files in `tureen.lock`, and gets typed TypeScript bindings generated from
one operation definition file. The runtime does not open a network listener
for a sidecar, and an extension never adds code to the runtime binary.

The normative design is [PLUGIN_SYSTEM](../../specs/core/PLUGIN_SYSTEM.md)
and [ADR 0017](../../specs/decisions/0017-sidecar-first-native-extensions.md).
This guide is the practical path; the protocol reference in those documents
is the contract for non-C++ helpers.

## Status

Milestones 1 and 2 are implemented and **VERIFIED** on Linux: package
model, operation registry, lockfile v2, `.tpak` format 2, POSIX sidecar
host, output streams, JS-to-native input streams, whole-body/bytes calls,
events, generated bindings and the C++ helper. The tests include the
WebKitGTK example self-test, which uploads a lazy stream larger than the
stream window, exercises partial consume and cancels an upload with
`AbortSignal`.

M3 is **VERIFIED** on hosted Windows and macOS runners for the sidecar
supervisor, staging and fake-signer contract: the Windows runner passes all
unit tests, `test_plugin_dist`, plugin lock/build/sign-command checks and the
packaged WebView2 plugin self-test (which also exercises M2 input streaming);
the macOS runner passes `plugin_runtime`, `plugin_dist`, macOS
staging/codesign unit tests and app self-tests. Real Apple Developer ID
signing/notarization and the macOS WKWebView M2 upload engine check remain
**UNVERIFIED** here.

Not implemented or verified yet:

- **M4: media-scale benchmark and soak results.** No performance claim is
  made here; the benchmark needs a reference media sidecar and dedicated
  disposable benchmark builders under the benchmark methodology.
- **macOS WKWebView M2 upload engine and real Apple signing/notarization.**
  Covered by platform-independent runtime/bridge tests and macOS unit tests,
  but not by a packaged WKWebView plugin upload self-test or a real notary
  run in this branch.
- **In-process C ABI loading.** The frozen ABI header remains for later
  trusted low-latency plugins; there is no loader.
- **OS sandboxing.** A sidecar runs with the user's privileges. Crash and
  memory-fault isolation is not a security sandbox; see the
  [security model](../../specs/security/SECURITY_MODEL.md#sidecar-extensions).

## Quick start

A complete worked example is
[`examples/native-extensions/hello`](../../examples/native-extensions/hello/README.md):
a C++ sidecar using the header-only helper
[`sdk/cpp/tureen_sidecar.hpp`](../../sdk/cpp/tureen_sidecar.hpp), generated
TypeScript bindings, and a TypeScript page that calls JSON, output stream,
input stream, event and whole-bytes operations in WebKitGTK.

```sh
cd examples/native-extensions/hello
./build.sh                       # compile sidecar, lock, generate bindings and page JS
tureen plugin verify
tureen dev                       # or tureen build with a release runtime
```

The rest of this guide explains each piece.

## Package layout

```text
my-app/
  tureen.json
  tureen.lock
  plugins/
    media/
      tureen-plugin.json
      ops/media.json
      prebuilt/linux-x64/media-sidecar
      prebuilt/windows-x64/media-sidecar.exe
      prebuilt/macos-arm64/media-sidecar
      js/index.ts                # generated
      media.md                   # generated
```

`tureen.json` declares each package under `plugins`:

```json
{
  "plugins": {
    "media": { "path": "plugins/media", "start": "lazy" }
  }
}
```

- The name is a lowercase identifier that is not a core module name.
- `path` is a project-relative directory inside the project; symlinks that
  leave the project are rejected.
- `start` is `lazy` (default: spawn on the first call) or `eager` (spawn
  when the app starts). A plugin that is never called costs nothing.

`tureen-plugin.json` describes the package:

```json
{
  "name": "media",
  "version": "1.0.0",
  "kind": "sidecar",
  "abi": 1,
  "minRuntime": "0.6.0",
  "ops": "ops/media.json",
  "permissions": ["media:decode"],
  "targets": {
    "linux-x64": "prebuilt/linux-x64/media-sidecar",
    "macos-arm64": "prebuilt/macos-arm64/media-sidecar",
    "windows-x64": "prebuilt/windows-x64/media-sidecar.exe"
  },
  "license": "MIT"
}
```

- `abi` is the sidecar protocol ABI; this runtime supports ABI 1.
- `ops` must be `ops/<name>.json`.
- `permissions` must equal the permissions declared in the ops file.
- `targets` lists a package-relative executable per target. Paths are
  checked to stay inside the package, and Windows targets must end in
  `.exe`.
- `license` and `sbom` (package-relative path) are optional metadata.

## Operation definitions

The ops file uses the same schema subset and strict parser as
`runtime/ops/*.json`, with `tier` set to `plugin`. Every operation starts
with `<name>.`, every permission with `<name>:`, and every event with
`<name>.`. Plugin-specific additions:

- A top-level `params` or `result` property may have `"type": "stream"`.
  Stream properties must be required, cannot be nullable or nested, and
  cannot be combined with `additionalProperties`. A result stream becomes a
  `ReadableStream<Uint8Array>` in TypeScript; an input stream parameter
  accepts `ReadableStream<Uint8Array> | ArrayBuffer | ArrayBufferView | Blob`.
- `streamChunkBytes` (4096–1048576, default 65536), `streamWindow`
  (1–16, default 4) and `timeoutMs` (0–3600000, default call timeout) set
  limits per operation.
- `body: true` sends one request body (up to 256 MiB) on the byte channel;
  a whole-result `bytes` schema returns a `Uint8Array`.
- A `path` scope can add `"acceptsUserGrants": ["fs:read"]` (and/or
  `"fs:write"`) to reuse existing dialog/drop grants without granting the
  plugin permission itself.
- `events` declares event names, payload schemas and optional
  `"lossless": true`.

Limits: at most 32 plugins per app, 256 operations per plugin, 1024 plugin
operations in total, 1 MiB canonical ops JSON per plugin and 4 MiB for the
resolved registry. Unknown keys, duplicate names, core-operation or
core-permission collisions and unsupported platforms are errors before a
window opens or a sidecar starts.

## Locking, verifying and generating

```sh
tureen plugin lock                 # verify packages and write tureen.lock v2
tureen plugin verify               # check every pin without writing
tureen plugin list --json          # packages, targets, operations, lock state
tureen plugin generate media       # write plugins/media/js/index.ts and media.md
```

`lock` validates `tureen.json`, every package manifest, ops file and target
binary, then records the manifest hash, the ops hash and each target's size
and BLAKE3 hash in `tureen.lock` version 2. A version 1 lockfile is still
read by the rest of the CLI; declaring plugins with a version 1 lock fails
with `E_LOCK_MISMATCH` until `tureen plugin lock` migrates it by writing
version 2. Writers preserve runtime entries.

`verify` refuses missing files, changed sizes or hashes, a version 1 lock
with declared plugins and unknown capability permissions. `doctor`, dev
start and release builds run the same checks. A changed binary or ops file
is never silently accepted.

`generate` accepts `--out <dir>` and `--api <specifier>` (default
`@tureen/api`). The generated TypeScript module maps declarations as
follows:

| Declaration | TypeScript |
|---|---|
| `params` JSON object | typed parameter interface |
| `params` property with `type: "stream"` | `ReadableStream<Uint8Array> \| ArrayBuffer \| ArrayBufferView \| Blob` passed through the bridge's `streams` option |
| `result` object with `type: "stream"` property | `ReadableStream<Uint8Array>` via `__tureen.stream(id)` |
| `body: true` input | extra `data: ArrayBuffer \| ArrayBufferView \| Blob` argument on `invokeBinary` |
| whole-result `bytes` | `Promise<Uint8Array>` |
| declared event | `on<Event>(handler)` using `listen` |

`tureen info` lists declared plugin names, `tureen doctor` verifies the
packages, `tureen permissions list` includes plugin permissions with an
`origin` of `core` or `plugin:<name>`, `tureen permissions explain` reports
the operation's `operationOrigin` and decision trace, and `tureen schema ops
--project <dir>` adds plugin parameter schemas annotated with `origin` and
`permission`.

## Permissions, scopes and user grants

Plugin operations pass through the same enforcement point as core
operations:

1. The operation exists and is available on the current target platform.
2. The calling window's capability grants its permission and does not deny
   it.
3. Arguments match the parameter schema; stream parameters are not JSON.
4. Scopes are checked. For a plugin `path` scope the runtime canonicalises
   the path (resolving symlinks and `.`/`..`) and denies runtime-private
   paths before the policy decision; the canonical path is sent to the
   sidecar.
5. The app authorizer hook runs, then the sidecar call is dispatched.

A static capability entry looks like:

```json
{
  "id": "media",
  "windows": ["main"],
  "permissions": ["media:decode", "fs:read"],
  "scopes": { "media": { "allow": ["$APPDATA/media/**"] } }
}
```

A plugin path scope does not see `fs` grants unless it opts in with
`"acceptsUserGrants": ["fs:read"]` or `["fs:write"]`. With the opt-in:

- the capability still has to grant both the plugin permission and the
  accepted `fs` permission;
- session and persisted grants keep their window, label and manifest-window
  binding rules;
- deny rules on either the plugin scope or the `fs` scope win;
- grants are rechecked against the canonical path and never cover
  runtime-private paths or an opted-out plugin scope;
- revoking the grant removes access immediately.

Scope names for plugins must be the plugin name or start with
`<name>.`, so a plugin cannot silently reuse core scope keys. The CLI is
offline and cannot see session or persisted grants; it reports static rules
and the decision trace.

## Runtime behaviour

The runtime validates the sidecar handshake before dispatch: protocol ABI,
plugin name/version and the exact sorted set of operations available on the
current target must match the registry. A sidecar cannot add, omit or
duplicate an operation; a mismatch quarantines it with `E_PROTOCOL`. A
handshake that does not complete within the start timeout is a start
failure (`E_TIMEOUT`) and quarantines the plugin rather than entering crash
backoff. A duplicate `welcome`, an unexpected binary frame for a control
port or a binary frame carrying the wrong direction for an input stream is
also a protocol violation.

Calls, events and streams:

- Output streams map to page `ReadableStream`s. Chunks travel with credit
  (`streamWindow` × `streamChunkBytes` bounded), the page pull requests are
  acknowledged back to the sidecar, and cancelling or timing out a stream
  sends `stream-close`. A stalled stream is closed by the runtime idle
  timer.
- Input streams are pulled from the page only while the sidecar has credit:
  the runtime posts a bounded `upload-pull` request to the bridge, the page
  reads at most `streamChunkBytes` from the source and POSTs one chunk to the
  `/__tureen/upload` route, and the runtime validates the outstanding pull,
  sequence number and size before forwarding the chunk to the sidecar.
  `ArrayBuffer`, typed arrays and `Blob` values are chunked in the bridge; a
  `ReadableStream` advances only on demand. Page abort/error sends
  `upload-error`/`upload-abort`; sidecar early close (`stream-close`) cancels
  the page source, and idle input streams time out with `E_TIMEOUT`. A
  successful result may leave input streams open in the Streaming call
  context until their `LAST` frame or abort. When the page is served from a
  Vite dev origin (`frontend.devServer: "vite"` or `devUrl`), the bridge uses
  the token-protected loopback dev server for the byte channel
  (`/__tureen/call`, `/__tureen/upload`, `/__tureen/stream/*`) and sends an
  unguessable per-window routing token header, so requests do not hit the
  Vite server and cannot be attributed to another window; missing or unknown
  tokens are rejected. The `cli_plugin_dev_origin` test verifies this routing
  against a loopback dev-origin page with two windows.
- A successful result may leave output streams open inside the live call
  context; events are delivered only while the context is Active or
  Streaming. Error, cancel, timeout, window close/navigation, crash or
  protocol violation closes all open streams of that call with one terminal
  outcome. Late results, events and stream frames for closed IDs are
  dropped with bounded tombstones: the most recent 256 closed stream IDs
  per generation, and up to 4096 cancelled calls still awaiting their
  terminal result. Exceeding the call limit quarantines the generation as
  unresponsive (`E_PROTOCOL`), so a sidecar cannot grow host memory or
  ignore cancellation forever.
- Sidecar results and events are validated against the declared schemas.
  Malformed frames, invalid UTF-8/JSON, duplicate keys, reserved header
  bits, oversize frames, sequence gaps, credit overruns, unknown IDs,
  duplicate results and undeclared events are protocol violations
  (`E_PROTOCOL`), not trusted data.
- A crash fails in-flight calls and open streams with `E_PLUGIN_CRASHED`,
  restarts the sidecar with bounded backoff, and quarantines it after
  repeated crashes. Other plugins and windows stay alive; window close or
  navigation cancels only that window's calls. Shutdown sends `shutdown`,
  waits a grace period, then kills the sidecar process group (or Windows
  Job Object).
- Binary verification (size and BLAKE3) runs before every spawn and restart.
  A missing or changed binary fails with `E_NOT_FOUND`/`E_SIGNATURE` and
  quarantines the plugin.

Development visibility:

- Lifecycle and bounded stderr lines are written to the runtime log with
  plugin name, generation and pid, and appear in `tureen logs` and the dev
  inspector's `plugins` panel. Sidecar stdout is protocol-only.
- The inspector's `ipc` panel records plugin call rows with
  `pluginOrigin`, `sidecarGeneration`, duration and result, plus a
  `stream-summary` row with `streamBytes`, `streamChunks`, `streamCredits`
  and input counts `inputBytes`, `inputChunks`, `inputCredits` (no payload
  contents). Declared plugin events use the
  existing `events` panel format.
- `tureen inspect` accepts the `plugins` panel in addition to the existing
  panels.

## Writing a sidecar

The wire protocol is normative in
[PLUGIN_SYSTEM](../../specs/core/PLUGIN_SYSTEM.md#sidecar-protocol): 16-byte
little-endian header, 1 MiB control JSON and binary frame limits, a
`hello`/`welcome` handshake, `call`/`result`/`event`/`cancel`/`stream-credit`/
`stream-close`/`shutdown` controls, and `$body`/`$bytes` reserved stream
ports. Binary mode on stdin/stdout is required; stdout must never carry
logs.

For C++17 plugins, [`sdk/cpp/tureen_sidecar.hpp`](../../sdk/cpp/tureen_sidecar.hpp)
is a header-only helper that implements framing, the handshake, strict JSON,
call dispatch, input stream credits, output stream credit accounting and
whole-result `$bytes` sending:

```cpp
#include "tureen_sidecar.hpp"
using namespace tureen::sidecar_sdk;

int main() {
  Sidecar sidecar("hello", "1.0.0", {"hello.greet"});
  return sidecar.run([](Call &call) {
    const Json *name = call.args.get("name");
    Json result = Json::object();
    result.set("message", Json::string("Hello, " +
      (name && name->is_string() ? name->text() : "") + "!"));
    call.ok(std::move(result));
  });
}
```

`Call` exposes the operation name, parsed arguments, collected body, output
stream ports (`call.output("frames")`, `call.produce(...)`), named input
streams (`sidecar.input_port("media.upload", "data")`, `call.on_input(...)`,
`call.close_input(...)`), `call.emit(...)`, and result helpers `ok`, `bytes`
and `fail`. A handler that reads an input stream calls `call.defer()` and
sends its one result from the input callback. The hello example shows input
streaming, a streamed producer, an event, JSON and whole-bytes paths.

Scripting languages implement the same wire protocol directly; no generated
runtime code or C ABI is involved.

## Packaging and signing

`tureen build` resolves the locked plugin registry for the target, embeds it
in the app's `.tpak` payload (asset pack format 2; format 1 packs read as
having no plugins), compiles assets and materialises the runtime. Sidecar
binaries are staged under the runtime executable's directory in
`sidecars/<plugin>/<binary>` (inside `Contents/MacOS` in a macOS bundle),
mode `0755`, and their staged size and BLAKE3 are rechecked against the
lock. Missing or changed bytes return `E_LOCK_MISMATCH` or `E_CONFIG`
without writing an artifact.

`--sign-command <cmd>` runs once for the main executable and once for each
staged sidecar, with `$TUREEN_SIGN_TARGET` and `$TUREEN_SIGN_PLUGIN` set.
macOS `--codesign` walks every Mach-O binary in the staged bundle (including
staged sidecars) before signing the `.app`, never with `--deep`. On Linux
the executable bit is preserved. `tureen build --worker` refuses projects
with plugins for now.

## Common errors

| Code | Meaning |
|---|---|
| `E_CONFIG` | Invalid `tureen.json` plugins, package, ops file, capability permission or symlink escape. |
| `E_LOCK_MISMATCH` | Missing v2 pin, changed manifest/ops/binary, or v1 lock with plugins. Run `tureen plugin lock`. |
| `E_SIGNATURE` / `E_NOT_FOUND` | Sidecar binary missing or size/BLAKE3 changed before spawn. |
| `E_PLUGIN_CRASHED` | Sidecar exited or crashed while work was in flight. It restarts with backoff. |
| `E_PROTOCOL` | Handshake or frame/result/event violation; the plugin is quarantined for the session. |
| `E_BUSY` | Plugin is restarting, quarantined or shutting down. |
| `E_UNSUPPORTED` | Operation is not available on this platform, or the engine has no byte channel for streaming uploads. |
| `E_PERMISSION_DENIED` | Capability, scope, deny rule, user-grant rule or reserved path rejected the call before spawn. |

See the [error index](errors.md) for all codes and the
[troubleshooting guide](troubleshooting.md) for first checks.
