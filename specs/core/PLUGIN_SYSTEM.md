# Plugin System

Status: **Draft**. [ADR 0017](../decisions/0017-sidecar-first-native-extensions.md)
proposes the sidecar-first design below. Nothing in this document beyond the
existing C ABI v1 header is implemented; the sidecar supervisor, protocol,
package locking and plugin operation registry are **not implemented**.

## Goals

- Let developers add native capabilities in any language that builds a
  target executable, without forking the runtime or making conventional apps
  compile native code.
- Keep native extensions optional: the runtime stays a prebuilt host and an
  app selects extensions as data in `tureen.json`, its package and its
  lockfile.
- Keep extensions under the same permission, scope and argument-validation
  model as official modules.
- Isolate native crashes: a failing media engine or codec must not crash the
  runtime or the editor window.
- Move large and continuous data (compressed media, raw frames, audio)
  efficiently with bounded memory, backpressure and cancellation.
- Keep one operation definition source for native validators, TypeScript
  bindings, reference docs, CLI and MCP schemas, and inspector traces.
- Provide a stable, versioned in-process C ABI for trusted low-latency
  extensions later without changing the frozen v1 interface.

## Non-goals

- An OS sandbox for sidecars. Sidecars run with the user's privileges and
  are not isolation for file, network or process access.
- Native surfaces, GPU textures or zero-copy frame handoff. Those need a new
  platform abstraction and are a separate future design.
- A registry download client, plugin marketplace or signed store artifacts in
  the first implementation. The first version resolves local package
  directories and pins them in `tureen.lock`.
- Sidecars on iOS (the OS does not allow spawning child processes) or
  Android in the first version.
- A generic RPC framework, raw pointers across process boundaries, or shared
  mutable JS/native objects.

## Plugin kinds

| Kind | Runs in | Language | Status | When to use |
|---|---|---|---|---|
| **JS plugin** | WebView | TypeScript | Existing concept | Pure frontend helpers composing existing operations |
| **Sidecar extension** | Separate supervised process | Any language producing a target executable | Default native mechanism; design in this document | Native libraries, media engines, crash-prone or heavy work, existing backends |
| **In-process native plugin** | Runtime process | C ABI (C, C++, Rust, Zig, Swift/C, Kotlin/C on Android) | ABI v1 frozen; loader and discovery **not implemented** | Trusted low-latency OS integration where process overhead is proven unacceptable |

Official modules (`fs`, `dialog`, `process`, ...) are trusted native code
statically linked into runtime profiles. They use the same operation registry
and policy engine as plugin operations, but they are not loaded from
packages.

## Relationship to process commands

`bundle.externalBin` and `modules.process.commands` remain the app-controlled
command API. They spawn declared tools with typed arguments, write text to
stdin through `process.write`, and receive UTF-8 `process.output` events. They
do not speak a binary protocol, have no sidecar supervisor, and are not the
extension mechanism. The process module is POSIX-only today (**VERIFIED**;
Windows returns `E_UNSUPPORTED`).

A sidecar extension is different in every contract that matters:

| Aspect | `process.commands` | Sidecar extension |
|---|---|---|
| Declaration | `modules.process.commands` | `plugins.<name>` plus `tureen-plugin.json` and ops files |
| Operations | `process.run` / `process.spawn` calls with command name | Typed operations in the shared registry, with schemas and permissions |
| Transport | Text stdin, captured/text stdout and stderr | Framed binary protocol on stdin/stdout (dedicated inherited pipes) |
| Binary data | Only `stdoutFile` or text fields | Raw binary frames with credit-based streams |
| Lifecycle | Page-owned handle, no restart | Runtime supervisor, lazy/eager start, backoff, quarantine |
| Program override | Optional `process.setProgramOverride` | Never; binary is resolved from the verified package/staged path |
| Security boundary | Declared command scope | Per-operation permissions, scopes and schema checks before dispatch |

Build staging helpers and target naming are shared. `bundle.externalBin`
stays unchanged for tools. No `process:*` permission is required to call a
plugin operation, and installing a plugin does not grant its permissions.

## Sidecars

A sidecar extension is a local package directory under the project:

```text
plugins/media/
├── tureen-plugin.json          # package manifest
├── ops/
│   └── media.json              # shared operation definition format
├── prebuilt/
│   ├── linux-x64/media-sidecar
│   ├── macos-arm64/media-sidecar
│   └── windows-x64/media-sidecar.exe
├── js/
│   └── index.ts                # generated bindings/docs (optional in v1)
├── sbom.cdx.json
└── LICENSE
```

The runtime starts one supervised process per plugin instance, sends typed
calls over a framed protocol, and maps declared streams to the page bridge.
Production never uses a listening socket: POSIX uses anonymous pipes
(`stdin`/`stdout`), Windows uses `CreateProcessW` with explicit inherited
anonymous pipe handles. A sidecar process is trusted code with the user's OS
privileges; the boundary provides crash and memory-fault containment, not
privilege reduction.

### tureen-plugin.json

The manifest is strict: unknown keys are errors, paths are package-relative
and may not contain `..`, escape through a symbolic link or be absolute.

```jsonc
{
  "name": "media",
  "version": "1.2.0",
  "kind": "sidecar",
  "abi": 1,
  "minRuntime": "1.0.0",
  "ops": ["ops/media.json"],
  "permissions": ["media:decode", "media:encode"],
  "targets": {
    "linux-x64": "prebuilt/linux-x64/media-sidecar",
    "macos-arm64": "prebuilt/macos-arm64/media-sidecar",
    "windows-x64": "prebuilt/windows-x64/media-sidecar.exe"
  },
  "license": "MIT",
  "sbom": "sbom.cdx.json"
}
```

| Key | Rule |
|---|---|
| `name` | Required. Lowercase `[a-z][a-z0-9-]{0,31}`. Must equal the `tureen.json` plugin key and the `module` field of every ops file. Must not equal a core module name or `tureen`. |
| `version` | Required semantic version. |
| `kind` | Required: `sidecar` in the first version. `native` is reserved for future in-process plugins; build/dev reject it with a clear "not implemented" error until a loader exists. |
| `abi` | Required integer. Sidecar protocol ABI major version; it must match the `protocol` field on the wire, and the runtime supports `1`. A future `kind: "native"` package uses this field for the C ABI version. |
| `minRuntime` | Required semantic version. The CLI and runtime refuse a runtime older than this. |
| `ops` | Required non-empty array of package-relative JSON files in the shared operation format. The file basename must equal the module name (`ops/media.json`). |
| `permissions` | Required array of permission names. It must equal the union of permissions declared by the ops files, and each must start with `name:`. |
| `targets` | Required non-empty object mapping a target from [TARGET_MATRIX](../product/TARGET_MATRIX.md) to a package-relative executable path. Desktop targets are supported by this design; mobile targets fail with `E_UNSUPPORTED`. Paths must be regular files and end in `.exe` on Windows targets. |
| `license`, `sbom` | Optional metadata copied into build notices/evidence where present. |

Hashes do not live in `tureen-plugin.json` in the local first version. They
are pinned in `tureen.lock` (see [Lockfile v2](#lockfile-v2)). A future
registry package format may sign the manifest and include file hashes; its
lockfile entries keep the same shape.

### tureen.json plugins

`tureen.json` gets one strict object map from plugin name to a local package
directory:

```jsonc
"plugins": {
  "media": { "path": "plugins/media", "start": "lazy" }
}
```

- `path` is required. It is a project-relative directory containing
  `tureen-plugin.json`; `..`, absolute paths and symbolic links that leave
  the project are refused.
- `start` is optional: `lazy` (default) or `eager`. No other keys are
  accepted. See [Lifecycle](#lifecycle-and-failure-isolation) for `eager`.
- The key must equal the package's `name`. Duplicate JSON keys, a plugin
  name that collides with a core module or `tureen`, and unknown keys are
  configuration errors.
- Capabilities still grant permissions explicitly (`"permissions":
  ["media:decode"]`); adding a plugin does not add a grant. Permission names
  and scopes become known to `tureen doctor`, `tureen permissions explain`
  and the runtime after resolving the package.
- Registry/store references can be added later without changing this
  concept. Until then a package can be fetched into `plugins/<name>` by any
  tool the developer uses; the lockfile pins the bytes.

### Operation definition files

Plugin ops files use the same JSON subset and structure as
`runtime/ops/<module>.json` ([ADR 0008](../decisions/0008-operation-definitions.md)):
`module`, `summary`, `tier` (must be `plugin` here), `permissions`, `ops`
and optional `events`. Every operation name starts with `name.`, every
permission with `name:` and every event with `name.`. Unknown keys are
errors.

Two schema additions support the binary data plane:

- A top-level property of `params` or `result` may have
  `"type": "stream"`. A stream in `params` is an input (JS to sidecar); a
  stream in `result` is an output (sidecar to JS). Stream properties are
  required in v1 and cannot be nullable, nested in arrays/objects or used
  with `additionalProperties`. An operation has at most 8 stream ports total.
  A `body: true` operation cannot also declare input stream properties; a
  whole-result `bytes` operation cannot also declare output stream
  properties.
- Operation fields `streamChunkBytes` (integer 4096–1048576, default
  65536), `streamWindow` (integer 1–16, default 4) and `timeoutMs` (integer
  0–3600000, default runtime call timeout; `0` means no call timeout) may be
  set on plugin operations. Stream idle timeout still applies.

Example:

```jsonc
{
  "module": "media",
  "summary": "Native media decode and encode.",
  "tier": "plugin",
  "permissions": {
    "media:decode": "Decode a media file into frames and metadata.",
    "media:encode": "Encode input frames to a media file."
  },
  "ops": [
    {
      "op": "media.decode",
      "summary": "Decode a media file. The result resolves when metadata is ready; frames arrive on a stream.",
      "params": {
        "type": "object",
        "properties": {
          "codec": { "type": "string", "enum": ["h264", "vp9", "prores"] },
          "source": { "type": "string", "format": "tureen-path", "maxLength": 4096 }
        },
        "required": ["codec", "source"]
      },
      "result": {
        "type": "object",
        "properties": {
          "width": { "type": "integer", "minimum": 1 },
          "height": { "type": "integer", "minimum": 1 },
          "frames": { "type": "stream", "description": "Raw frame chunks in decode order." }
        },
        "required": ["width", "height", "frames"]
      },
      "permission": "media:decode",
      "scope": { "name": "media", "kind": "path", "param": "source", "required": true },
      "platforms": ["linux", "macos", "windows"],
      "streamChunkBytes": 262144,
      "streamWindow": 4,
      "since": "0.7.0",
      "stability": "experimental"
    }
  ],
  "events": [
    {
      "event": "media.progress",
      "summary": "Decode progress for the active call.",
      "lossless": false,
      "payload": {
        "type": "object",
        "properties": { "frame": { "type": "integer" }, "total": { "type": "integer" } },
        "required": ["frame"]
      }
    }
  ]
}
```

Scope names for plugins must be `name` or start with `name.`, so a plugin
cannot silently reuse a core scope key such as `fs`. Scope kinds remain
`path`, `url` and `value`; path scope variables and deny rules work as for
core operations.

## Shared operation model

### Registry and verification

There is one registry in the runtime:

- Core operations are the static generated table from `runtime/ops/*.json`
  (`runtime/src/generated/ops.cpp`), generated by `tureen-opgen`.
- Plugin operations are loaded as canonical data from the resolved plugin
  registry. In development the CLI verifies the local package files against
  `tureen.lock` and writes a resolved registry that `tureen-dev-runtime`
  reads. In a release build the CLI validates the same definitions, emits the
  canonical table and binary hashes, and embeds them in the `.tpak` app
  payload (format 2, with v1 packs reading as zero plugins).
- The runtime parses the registry with the bounded JSON parser and
  constructs immutable operation entries. It rejects, before any window
  opens or plugin starts: unknown fields, invalid names, duplicate
  operation/permission/event names, collisions with core operations, a
  permission not declared by the plugin manifest, an event not prefixed by
  the plugin name, unsupported platform lists, oversized tables or schemas
  beyond depth 64, and unsupported protocol/ABI versions. The runtime never
  accepts operation definitions from a sidecar process.
- The handshake's advertised op list must exactly equal the declared set for
  that plugin. Missing, extra or duplicate operations fail startup with
  `E_PROTOCOL`; a sidecar cannot opt out of an op silently or add one.

Limits for the registry: at most 32 plugins per app, 256 operations per
plugin, 1024 total plugin operations, 1 MiB of canonical registry JSON per
plugin and 4 MiB total. Exceeding a limit is a build/config error in CLI
tools and `E_LIMIT` at runtime load.

### Dispatch checks

Every page call goes through the existing single enforcement point
(`runtime/src/core/runtime.cpp`, `check_call`), extended to look up plugin
operation entries:

1. The operation must exist and be available on the current platform.
2. The permission must be granted by an applicable capability for the
   window and origin.
3. Arguments are validated against the operation parameter schema.
   Stream-typed parameters are not accepted as JSON; the bridge must supply
   real byte sources and the runtime allocates stream ports itself.
4. Scopes are checked by the policy engine. Path arguments are additionally
   resolved and canonicalised by the runtime (symlinks, `.`/`..`, reserved
   private paths, platform case rules) and checked again before the
   canonical path is sent to the sidecar. A failed check returns
   `E_PERMISSION_DENIED` or `E_INVALID_ARGUMENT` without starting or
   contacting the sidecar.
5. The app authorizer hook runs last, as for core calls.
6. Only then does the runtime allocate a sidecar call ID and stream IDs and
   write a `call` control frame.

Sidecar results are validated against the result schema before the page
sees them. Malformed JSON, unknown fields, invalid result values or
undeclared events are protocol violations (`E_PROTOCOL`), not trusted data.
A result error uses the stable error registry; unknown codes are mapped to
`E_INTERNAL` or rejected according to the protocol section below.

### TypeScript bindings and native helpers

`tureen-opgen` and the CLI's plugin tooling share one parser for operation
definitions. For a plugin package, `tureen plugin generate <path>` emits the
typed binding module (`js/index.ts`) and reference documentation from the
same ops files. Core generated files in `runtime/src/generated/`,
`sdk/api/src/` (except `core.ts`) and `docs/reference/` are never edited by
hand; plugin output lives in the plugin package or an app-chosen generated
directory.

Generated JS signatures map binary declarations as follows:

| Operation declaration | TypeScript caller/result | Page bridge transport |
|---|---|---|
| `params.body: true` | `body?: ArrayBuffer \| ArrayBufferView \| Blob` | Existing POST body on byte channel (up to 256 MiB) in M1 |
| Result type `bytes` | `Promise<Uint8Array>` | Existing raw-byte response in M1 |
| `params` property `type: "stream"` | `ReadableStream<Uint8Array> \| ArrayBuffer \| ArrayBufferView \| Blob` (JS to native, M2) | New streaming upload path, consumed through a credit-limited `WritableStream` pump, see [IPC gap](#js-to-native-streams-gap) |
| `result` property `type: "stream"` | `ReadableStream<Uint8Array>` | Existing pull stream `__tureen.stream(id)` with credit |
| Declared event | `listen("media.progress", handler)` | Existing runtime event path |

The generated binding calls the public `@tureen/api` invocation helpers; it
does not introduce a second RPC API. A native sidecar helper (provided by a
plugin's language library) implements the same protocol framing and exposes
operation handlers, streams and cancellation; the wire contract below is the
normative definition. In a JavaScript/Node helper, input ports arrive as
`ReadableStream<Uint8Array>` (the handler reads them) and a handler writes an
output port through a `WritableStream<Uint8Array>` (or `write`/`end`
callbacks) that waits for credit and serializes frames; non-JS helpers get
equivalent blocking or callback read/write calls. A page upload is the
reverse: the page supplies a `ReadableStream<Uint8Array>` (or bytes) and the
runtime writes chunks into a bounded `WritableStream`-like sink on the
sidecar side only as credits allow. `ArrayBuffer`/`Uint8Array` remain the
representation for one-shot buffers; no raw pointer or shared mutable JS
object crosses the bridge.

### CLI, inspector and events

- `tureen info`, `tureen doctor`, `tureen plugin list|verify|generate`,
  `tureen schema ops` (dev/runtime registry) and `tureen permissions
  explain` include plugin operations and permissions with an origin field
  (`core` or `plugin:<name>`). They validate plugin windows/caps as errors
  where appropriate.
- The dev inspector's IPC panel records the operation, origin plugin,
  sidecar generation, duration, result/error and stream byte/credit counts
  without payload contents. The events panel records declared plugin event
  names/directions without payloads. Permissions traces remain the existing
  decision format.
- Sidecar lifecycle records (start, ready, crash, restart backoff,
  quarantine, stop) and bounded stderr log lines are written to the runtime
  log with plugin name, generation and pid, and appear in `tureen logs` and
  inspector log views. A sidecar's stdout is protocol-only and is never
  treated as a log.
- Plugin events declared in the ops file are emitted only for an active call
  and routed to the window that owns that call. The runtime validates the
  event name and payload schema before using the existing event path and
  coalescing rules (`lossless: true` skips coalescing). Events after a call's
  terminal outcome are dropped; events for a call ID that never belonged to
  the plugin are a protocol violation.

## Lockfile v2

`tureen.lock` currently has `lockfileVersion: 1` and a `runtimes` array
([ADR 0009](../decisions/0009-runtime-store-and-pack-formats.md)). Version 2
adds plugin pins:

```json
{
  "lockfileVersion": 2,
  "runtimes": [
    { "name": "runtime", "version": "0.6.0", "target": "linux-x64", "profile": "minimal", "flavor": "release", "manifest": "<64-hex>" }
  ],
  "plugins": [
    {
      "name": "media",
      "version": "1.2.0",
      "abi": 1,
      "manifest": "<64-hex blake3 of tureen-plugin.json>",
      "files": [
        { "path": "ops/media.json", "size": 1234, "blake3": "<64-hex>" },
        { "path": "prebuilt/linux-x64/media-sidecar", "target": "linux-x64", "size": 56789, "blake3": "<64-hex>" }
      ]
    }
  ]
}
```

Rules:

- `plugins` entries are sorted by `name`; `files` are sorted by `path`.
  Each file entry has a package-relative path, positive size and 64
  lowercase hex BLAKE3. Binary entries carry their target; ops entries do
  not. Paths use `/`, have no `.`/`..` segments or backslashes, and must
  match the package manifest's `ops` and `targets` entries. Duplicate plugin
  names, paths or target entries are errors.
- `manifest` is the BLAKE3 hash of the exact `tureen-plugin.json` bytes at
  lock time. `name`, `version` and `abi` in the lock entry must match the
  manifest. All declared target binaries and all ops files are pinned, so a
  later build for another target uses the same package identity.
- Readers accept `lockfileVersion` 1 and 2. Version 1 must contain only
  `lockfileVersion` and `runtimes`; if it contains `plugins` or unknown keys
  it is rejected. A version 1 lock is read as zero plugins.
- New CLI versions write **only** version 2. Any lockfile write (runtime
  locking, plugin locking) upgrades a version 1 file to version 2, keeps the
  `runtimes` entries and writes a `plugins` array (possibly empty).
- Version 2 must contain `lockfileVersion`, `runtimes` and `plugins` and no
  other top-level keys. Versions other than 1 or 2 are refused with
  `E_LOCKFILE` and a message that the CLI and lockfile versions differ.
  Older CLIs already reject any version other than 1, so they fail closed on
  a v2 file instead of silently ignoring plugin pins.
- A project that declares `plugins` with a version 1 lock cannot build or
  run them; `tureen build` and `tureen dev` fail with `E_LOCK_MISMATCH` and
  tell the user to run `tureen plugin lock`. That command verifies the
  package and writes version 2.
- If a plugin entry is missing, or a manifest/ops/binary size or hash
  differs between package and lock, `tureen build` and `tureen dev` fail
  with `E_LOCK_MISMATCH`. They never stage or spawn unverified bytes.
- `tureen plugin lock [name]` validates every ops file and the manifest,
  hashes the manifest, ops files and every declared target binary, and
  writes the v2 entries. It refuses missing targets, symlinks leaving the
  package, files that are not regular files, and permissions/ops
  inconsistencies. It does not compile native code; the plugin author's
  build puts binaries in `prebuilt/<target>/` first.
- `tureen plugin verify [name]` re-checks the package against the lock
  without writing. `tureen doctor` reports the same problems with fixes.

## Build staging and platform signing

For a build targeting `T`:

1. The CLI resolves `plugins` from `tureen.json`, verifies each package
   against `tureen.lock` v2, checks `abi == 1`, `minRuntime <=` runtime
   version and that `targets[T]` exists. Missing target: `E_UNSUPPORTED`
   with the target name. Bad ABI/runtime: `E_UNSUPPORTED`/`E_PROTOCOL`.
2. `tureen-opgen` validation runs on all ops files. The CLI emits the
   canonical plugin registry (plugin names, versions, ABI, ops tables,
   event tables, platform lists and binary relative paths with BLAKE3 and
   size) into the `.tpak` format 2 payload next to the manifest.
3. The selected target binary is copied to
   `sidecars/<plugin>/<basename>` below the staged executable directory:
   `Contents/MacOS/sidecars/<plugin>/<basename>` inside a macOS `.app`, and
   `<app-root>/sidecars/<plugin>/<basename>` on Linux and Windows. POSIX
   mode is `0755`; Windows keeps the `.exe` suffix. Symbolic links and
   collisions are errors. The copied bytes are re-hashed against the lock
   after staging.
4. Platform signing runs over the bundle including sidecar binaries before
   archives/installers are written. The runtime verifies each staged
   binary's size and BLAKE3 before the first spawn and again after a restart
   or dev relock; a mismatch fails the start with `E_SIGNATURE` and does not
   execute the file. Hash verification narrows accidental/tamper drift; the
   OS signature on the package remains the stronger guarantee.

Platform constraints:

- **macOS.** Nested executables must be signed before the outer app
  (`codesign` with the hardened runtime, then notarization). The existing
  `codesign_app` and `--sign-command` hooks must cover every staged sidecar,
  not only the main executable. Unsigned nested binaries are blocked by
  Gatekeeper on other machines. macOS runtime coverage in this repository is
  limited; the POSIX supervisor path is shared with Linux but macOS needs
  its own run before being called verified.
- **Windows.** Sidecars require the new Windows process backend described
  below; the existing `process` module gap does not block staging but blocks
  execution. The staged `.exe` must be covered by Authenticode signing before
  packaging (`--sign-command` needs a multi-file contract as well). SmartScreen
  reputation and antivirus behavior are platform concerns and **no evidence**
  of a problem or pass exists yet.
- **Linux.** Preserve the executable bit in tar/AppImage/deb/rpm outputs.
  Flatpak/Snap sandbox policies need separate tests; they may restrict
  spawning or access to staged paths (**UNVERIFIED**). Production uses no
  listener on any platform.
- **Mobile.** iOS cannot spawn child processes for this purpose
  (**impossible** on the platform's app model), and Android sidecar packaging
  and supervisor support are **not implemented**. A build targeting a mobile
  platform with a sidecar plugin fails with `E_UNSUPPORTED`; mobile native
  extensions remain future in-process C ABI work.

## Development loop and version negotiation

`tureen dev` verifies `plugins` against the lock, writes a resolved plugin
registry for `tureen-dev-runtime` (under the project's `.tureen/` state; not
committed) and lets the dev runtime spawn the verified package binary for the
host target, or a staged copy if configured. The binary path is canonical and
supplied by the runtime registry, never by a page or `PATH` lookup.

- Sidecar binaries are not compiled by Tureen in v1. The plugin author builds
  them with their own toolchain into `prebuilt/<target>/`, then runs
  `tureen plugin lock`; `tureen plugin generate` refreshes bindings/docs.
- While a plugin's files differ from the lock, `tureen dev` refuses that
  plugin and prints the lock command. After `tureen plugin lock` updates the
  lock, the dev runtime notices the changed registry/lock, stops the old
  sidecar generation (cancelling its calls with `E_CANCELLED`) and starts a
  new one on the next call. In-flight work is not hot-swapped.
- A change to `tureen.json` `plugins` (path or `start`) is a manifest/config
  change; dev reload validates and restarts plugin supervisors as needed.
- `tureen build` never runs plugin build commands and never falls back to
  `PATH` or another target. An app build with no plugins works unchanged.

Version negotiation has three levels:

| Level | Checked when | Failure |
|---|---|---|
| Package `minRuntime` | lock/build/dev | `E_UNSUPPORTED` with required/current runtime version |
| Package `abi` vs runtime supported sidecar protocol | parse/build and handshake | `E_PROTOCOL` (build refuses unsupported ABI) |
| Handshake `welcome.protocol` and ops set | sidecar start | `E_PROTOCOL`, terminate and quarantine |

Protocol 1 is the current major; additive compatible fields need negotiation
or a new protocol ABI, and breaking changes increment `abi` and the wire
`protocol`. A package never loads a sidecar binary from another target or
falls back to a `PATH` name.

## Sidecar protocol

### Transport

- The runtime creates two anonymous byte pipes per sidecar: runtime → sidecar
  (child fd 0 / inherited read handle) and sidecar → runtime (child fd 1 /
  inherited write handle), plus a separate stderr pipe (child fd 2) for logs.
  All other inherited descriptors are closed. No shell, no TCP/UDP/Unix
  socket, no named pipe, no listening endpoint.
- On POSIX the runtime forks/execs the canonical binary with an explicit
  argv (`argv[0]` = package binary path, no extra args), a sanitized minimal
  environment (`HOME`, `TMPDIR`, `LANG`, `LC_ALL` when present, plus
  `TUREEN_SIDECAR_PROTOCOL=1`; no parent secrets or config), a new process
  group/session so the runtime can terminate the whole tree, and pipes set
  close-on-exec except the three standard descriptors. Common tools on the
  system can still be invoked by the sidecar itself, but the runtime adds no
  `PATH` or shell.
- On Windows the runtime uses `CreateProcessW` with an explicit command line
  and Unicode environment block, no shell, anonymous inherited pipes via
  `STARTUPINFOEX` handle inheritance restricted to the declared handles, no
  console window, and a Job Object with `KILL_ON_JOB_CLOSE`. The child must
  treat stdin/stdout as binary (`_setmode(..., _O_BINARY)` or raw handles)
  so bytes `0x0A`, `0x0D` and `0x1A` are not translated. The runtime uses
  native handle reads/writes, never text-mode CRT I/O.
- Runtime I/O uses dedicated per-sidecar reader/writer threads (or
  non-blocking platform I/O), never the UI/main thread. Blocking on a pipe
  stalls only that sidecar's queue. Writes are bounded and control frames
  have priority over queued binary chunks. On app shutdown, closing the job
  object/process group kills the sidecar tree even if it ignores the
  protocol.
- No arbitrary arguments or environment are accepted from `tureen.json`,
  the package or the page in v1. Application configuration travels as typed
  operation arguments. The handshake carries read-only metadata and the
  runtime-computed canonical app data/resource directories; those paths grant
  no authority (`fs` scopes and per-operation args still govern page calls).

### Framing

Every frame is a 16-byte little-endian header followed by `length` payload
bytes:

```c
/* Wire fields, serialized explicitly; do not rely on C struct packing. */
struct tureen_sidecar_header {
  uint32_t length;    /* payload bytes after this header */
  uint8_t  kind;      /* 1 = control JSON, 2 = binary chunk */
  uint8_t  flags;     /* bit 0 = LAST on binary; bits 1-7 must be 0 */
  uint16_t reserved;  /* must be 0 */
  uint32_t stream;    /* 0 for control; nonzero stream id for binary */
  uint32_t seq;       /* 0 for control; chunk index from 0 for binary */
};
```

- The header is read as 16 bytes. `length` is checked against the per-kind
  limit **before** allocating or reading the payload. A truncated header or
  payload, trailing bytes after a control object, non-zero reserved fields,
  unknown kind or flags, or a `length` over the limit is a protocol
  violation. `length = 0` is valid only for a binary `LAST` frame (an empty
  stream end); a control frame with zero payload is invalid.
- Control payloads are strict UTF-8 JSON objects parsed by the bounded JSON
  parser with depth ≤ 64, duplicate keys rejected, unknown keys rejected per
  message, and total size ≤ 1 MiB. No partial JSON or trailing bytes.
- Binary payloads are raw bytes; the `stream` and `seq` fields identify the
  stream and its 0-based chunk sequence. They are never base64 or JSON.
- Sequence and stream state are validated before dispatch to the operation.
  Any violation is fatal to the generation (see
  [Protocol violations](#protocol-violations-and-error-codes)).

### Handshake

The runtime sends the first frame after spawn:

```json
{
  "k": "hello",
  "protocol": 1,
  "runtime": "0.7.0",
  "target": "linux-x64",
  "plugin": "media",
  "pluginVersion": "1.2.0",
  "app": { "id": "com.example.editor", "version": "1.0.0" },
  "paths": { "appData": "/data/com.example.editor", "resources": "/opt/app/resources" },
  "limits": {
    "controlBytes": 1048576,
    "maxChunkBytes": 1048576,
    "maxStreamsPerCall": 8,
    "maxOpenStreams": 64,
    "maxInflightCalls": 1024
  }
}
```

The sidecar must answer with a `welcome` control frame within 5 s (the
handshake timeout) and before any other frame:

```json
{
  "k": "welcome",
  "protocol": 1,
  "plugin": "media",
  "pluginVersion": "1.2.0",
  "ops": ["media.decode", "media.encode"]
}
```

`ops` is the sorted list of operations this binary implements. It must equal
the registered operation set for the plugin exactly. A protocol mismatch,
name/version mismatch, missing/extra op, early binary frame, timeout or
invalid JSON terminates the starting process: waiting calls get `E_PROTOCOL`
or `E_TIMEOUT` (handshake timeout) and the failure counts as a start failure.
No call is written before `welcome`. Protocol 1 has no partial negotiation;
future compatible features will be negotiated by a new protocol version or
an explicit feature list in a later spec.

### Control messages

After handshake, control frames are JSON objects with `k`:

| Message | Direction | Fields | Meaning |
|---|---|---|---|
| `call` | host → sidecar | `id`, `op`, `args`, optional `streams`, optional `timeoutMs` | Dispatch one validated operation call |
| `cancel` | host → sidecar | `id` | Stop the call and its streams; page already sees `E_CANCELLED` |
| `result` | sidecar → host | `id`, `ok`, `value` or `error` | Exactly one terminal outcome per call |
| `event` | sidecar → host | `call`, `name`, `payload` | Declared event for an active call |
| `stream-credit` | both | `stream`, `n` | Grant `n` more chunk credits to the stream's sender |
| `stream-close` | both | `stream`, `code`, optional `message` | Abort/close a stream with a stable error code |
| `shutdown` | host → sidecar | `deadlineMs` | Stop accepting calls, finish or cancel, exit within grace |

`call` example:

```json
{
  "k": "call",
  "id": 41,
  "op": "media.decode",
  "args": { "codec": "h264", "source": "/media/clip.mp4" },
  "streams": {
    "frames": { "id": 102, "chunkBytes": 262144, "window": 4 }
  },
  "timeoutMs": 0
}
```

`args` contains only the JSON-valued validated parameters. Stream-valued
parameters are listed in `streams` keyed by their schema property name, with
a runtime-allocated stream id, the operation's `chunkBytes` and initial
window. Reserved port names `$body` (for `body: true`) and `$bytes` (for a
whole-result `bytes`) use the same descriptor and stream state machine, so
one-shot binary bodies and results are bounded and credit-controlled like any
other stream. Stream ports in v1 are required, so every declared port has a
descriptor.

`result` examples:

```json
{ "k": "result", "id": 41, "ok": true, "value": { "width": 1920, "height": 1080 } }
{ "k": "result", "id": 41, "ok": false,
  "error": { "code": "E_IO", "message": "unsupported profile", "details": { "codec": "h264" } } }
```

For an operation with output stream ports, `value` contains only the JSON
result fields; stream ports are delivered on their stream IDs. The `result`
resolves the call when metadata is ready and streams may continue afterward.
For a whole-result `bytes` operation, the call resolves after `$bytes` ends
and its `result` control frame arrives. For an error result, the sidecar
must send no further binary frames on that call's streams; the host closes
them with the same error if they are still open.

`event` example:

```json
{ "k": "event", "call": 41, "name": "media.progress", "payload": { "frame": 120, "total": 900 } }
```

The name must be declared in the plugin's events table, the payload must
validate against its schema, and `call` must be an active call from this
generation. The host emits it to the window that owns the call through the
normal event path, applying `lossless` or the normal coalescing rate limit.
Events arriving after a call's terminal result or cancel are dropped;
events for an unknown call ID are a protocol violation.

`stream-credit`, `stream-close` and `shutdown` are detailed below. Sidecar
stderr is not a control frame: the runtime reads it line by line, bounds each
line (8 KiB, excess discarded with a truncation marker) and rate-limits log
forwarding (64 KiB/s per sidecar) so a broken sidecar cannot flood the
runtime log. Stdout is protocol-only.

### Streams, credits and flow control

Each stream is unidirectional and has one sender and one receiver, fixed for
the call:

- An input port (in `params`) sends bytes from the JS source through the
  runtime to the sidecar.
- An output port (in `result`) sends bytes from the sidecar through the
  runtime to a JS `ReadableStream`.
- `$body` is an input port; `$bytes` is an output port.

A stream begins with the receiver's initial credit of `window` chunks (from
the `call` descriptor; default 4, max 16). Credits count chunks, not bytes.
The sender tracks `credit` and decrements it for every binary frame it sends
(including a zero-length `LAST`); it must never send without credit. The
receiver grants more credit with `stream-credit {stream, n}` after it has
consumed/buffered-freed chunks; outstanding credit never exceeds the
declared window. A receiver's buffer is therefore bounded by
`window * chunkBytes` per stream. Sender chunk payloads must be ≤
`chunkBytes`; the host also enforces the global 1 MiB hard cap. Chunks carry
`seq` starting at 0 and increment by 1 in pipe order. `LAST` is set exactly
once on the final frame (which may be zero-length). After `LAST`, the sender
sends no more frames for that stream and the receiver closes the stream when
it consumes `LAST` and reaches EOF.

Typical output-stream flow:

```text
Host                                              Sidecar
  |-- call {id:41, op:"media.decode", streams:{frames:{id:102, window:4}}} -->|
  |<-- result {id:41, ok:true, value:{width:1920, height:1080}} --------------|
  |<-- binary {stream:102, seq:0..3} (up to 4 chunks) ------------------------|
  |-- stream-credit {stream:102, n:2} (page drained two chunks) ------------->|
  |<-- binary {stream:102, seq:4..5} -----------------------------------------|
  |<-- binary {stream:102, seq:6, LAST} --------------------------------------|
  |-- credit/close as the page drains or cancels ----------------------------->|
```

Credits propagate end to end:

- **Output (sidecar → runtime → page).** The runtime has the initial window
  buffer. It writes binary frames into a bounded per-stream queue; the page
  `ReadableStream` pull request drains one chunk at a time through the
  existing byte-channel stream route. When a chunk is delivered or dropped,
  the runtime grants one credit to the sidecar. A slow page stops pulls,
  credits stop, the sidecar's write blocks or buffers within its window, and
  memory stays bounded through to the sidecar's decoder.
- **Input (page → runtime → sidecar, M2).** The runtime pulls from the JS
  `ReadableStream` only while it has credit from the sidecar. It writes one
  chunk per available credit. A slow sidecar stops granting credit, pulls
  stop, and the page source is backpressured. M1 exposes only one-shot
  `body: true` uploads on the existing byte channel; the bridge work for
  continuous JS-to-native streams is a separate milestone (see
  [JS-to-native streams gap](#js-to-native-streams-gap)).

Close/error behavior:

- Normal end is `LAST` from the sender. For an output stream the page's
  reader closes after its queue drains; for an input stream the sidecar sees
  end-of-stream on that port.
- Abort is `stream-close {stream, code, message?}`. On receiving it, an
  endpoint stops that stream, releases buffers and sends a `stream-close`
  acknowledgement once if it has not already sent one. Binary frames that
  were already in flight before the peer processed the abort are read and
  discarded without dispatch; frames for a stream after both endpoints have
  closed are a protocol violation. The page sees one terminal outcome: the
  reader errors with `TureenError(code)`, or a cancelled stream ends with
  `E_CANCELLED`. Abort tombstones are bounded (256 per sidecar generation);
  a clean stream deletes its state when both sides finish.
- A call error or `cancel` aborts all still-open streams of that call with
  the same code (or `E_CANCELLED`); no stream outlives its call.

No raw pointer, file descriptor or shared-memory address crosses the
protocol. Buffers are copied into/out of bounded queues at each edge. The
cost of copies is measured by the media benchmark; shared memory/GPU handoff
is deliberately out of scope.

### Cancellation, close and error races

A page call has exactly one terminal outcome: success, structured error,
`E_CANCELLED`, or `E_TIMEOUT`. The runtime owns the page-side state machine.
A sidecar call has exactly one terminal `result` control frame. Sidecar call
IDs are allocated monotonically per generation and never reused, so a late
frame cannot be confused with a new page call.

- `AbortSignal`, call timeout, window close or navigation settles the page
  call immediately and sends `cancel` for its sidecar call ID. The runtime
  marks the sidecar call as a tombstone (bounded to 4096 per generation),
  drops any late result/event/stream frames for it and removes the tombstone
  when the sidecar's terminal `result` arrives or the process ends. Cancelled
  call IDs are never dispatched again. The sidecar must stop work, end its
  streams and return a `result` (preferably `E_CANCELLED`); it must not wait
  for credit to send the result.
- If the page cancels or times out while the sidecar is still starting, the
  call never becomes a sidecar call; the supervisor start is shared. If no
  other waiter and no `eager` demand remain, the supervisor may abort the
  start and return to `Stopped`; otherwise the process finishes handshake and
  stays ready. Each waiting caller gets its own single terminal outcome.
- `timeoutMs` on a call is enforced by the runtime; the value sent to the
  sidecar is advisory for cooperative work. A timeout follows the same
  cancel path. Streams use the 60 s idle timeout (no credit movement or data)
  rather than the call timeout once established.
- Duplicate `result` frames, results for unknown IDs, credits on closed
  streams, frames beyond credit, sequence gaps, binary frames after `LAST`
  (beyond an acknowledged abort race) and unknown control keys are protocol
  violations. They terminate the generation; calls in flight fail with
  `E_PLUGIN_CRASHED` (already-settled calls stay settled) and the plugin
  enters quarantine.

### Limits

Defaults apply per sidecar generation and are echoed in `hello.limits`;
operation declarations may set `streamChunkBytes`, `streamWindow` and
`timeoutMs` within the hard caps.

| Limit | Default | Hard cap / behavior |
|---|---|---|
| Sidecar processes per app | 8 | One per plugin; excess plugin start returns `E_LIMIT` |
| In-flight calls per plugin | 1024 | Existing per-window limit of 1024 also applies; excess `E_LIMIT` |
| Open streams per plugin | 64 | Existing per-window open stream limit also applies |
| Stream ports per call | 8 | Schema validation error beyond this |
| Control frame payload | 1 MiB | Strict UTF-8 JSON, depth ≤ 64, unknown keys rejected |
| Binary chunk payload | `streamChunkBytes` (default 64 KiB) | ≤ 1 MiB hard cap |
| Stream window | `streamWindow` (default 4 chunks) | ≤ 16 chunks; per-stream buffer ≤ `window * chunkBytes` |
| Buffered stream bytes per plugin | 64 MiB | Exceeding pauses reads/credits, does not grow queues |
| Queued control frames per sidecar | 4 MiB | Calls fail `E_LIMIT`/`E_BUSY`; cancel/shutdown always reserve a slot |
| Handshake timeout | 5 s | Start fails; waiting calls settle once |
| Default call timeout | 30 s (op may set `0` for none) | Caller may override up to 1 h (`E_TIMEOUT`) |
| Stream idle timeout | 60 s | Aborts stalled stream (`E_TIMEOUT`) |
| Cancel/abort tombstones | 4096 calls / 256 streams | Protocol violation if exceeded |
| Sidecar stderr | 8 KiB line, 64 KiB/s | Truncated/rate-limited, never blocks protocol |
| Shutdown grace before terminate | 2 s | Then process-group/job-object kill after a further 2 s |

These are runtime memory bounds, not an OS memory limit on the sidecar.
Platform sandboxing, `RLIMIT`/Job Object memory caps and cgroup limits are
**not implemented**; a sidecar can still allocate as much memory as the OS
allows the user.

### Protocol violations and error codes

Framing, UTF-8/JSON, unknown keys, bad message shapes, invalid stream state,
credit violations, result schema mismatches and undeclared events are
protocol violations. The runtime terminates the sidecar, fails its in-flight
operations with `E_PROTOCOL` (or `E_PLUGIN_CRASHED` if the process already
exited), logs a bounded reason, and quarantines that plugin for the app
session to avoid a deterministic crash/restart loop.

Stable error codes used by this design:

- Existing registry codes (`E_INVALID_ARGUMENT`, `E_NOT_FOUND`,
  `E_UNSUPPORTED`, `E_CANCELLED`, `E_TIMEOUT`, `E_LIMIT`, `E_IO`, `E_BUSY`,
  `E_SIGNATURE`, `E_INTERNAL`, and the rest of
  [API_DESIGN](API_DESIGN.md#errors)) keep their meanings. A sidecar error
  code must be one of the registry codes other than the host-reserved
  `E_PROTOCOL` and `E_PLUGIN_CRASHED`; unknown or malformed codes are a
  protocol violation. Error messages are bounded and details are validated
  JSON with no secrets.
- New additive code **`E_PROTOCOL`**: malformed frames/control messages,
  handshake/version/ops mismatch, invalid result or event, or protocol state
  violation.
- New additive code **`E_PLUGIN_CRASHED`**: the sidecar exited, was killed by
  a signal or crashed while the call/stream was in flight. Details carry
  plugin name, generation and exit status, never payloads.
- Start failures before a call can be dispatched use `E_NOT_FOUND` (missing
  staged binary), `E_SIGNATURE` (lock/hash mismatch), `E_UNSUPPORTED`
  (protocol/runtime/target unsupported), `E_TIMEOUT` (handshake timeout) and
  `E_LIMIT` (process/queue caps). Calls arriving while a plugin is backing
  off or quarantined get `E_BUSY` with a safe retry hint when one exists.

## Lifecycle and failure isolation

The runtime owns a supervisor per plugin instance:

```text
Stopped ──call/eager──▶ Starting ──welcome──▶ Ready
   ▲                       │ failure/timeout       │ crash/exit
   │                       ▼                       ▼
   └──shutdown── Stopping ◀──shutdown── Backoff ◀──┘
                           ▲                 │ retry time / call
                           │                 ▼
                        Quarantined ◀── max crashes or protocol violation
```

- **Start policy.** Lazy by default: the first call to any operation of a
  plugin starts it. Concurrent first calls share one start and are
  dispatched only after `welcome`. `"start": "eager"` in `tureen.json` starts
  the plugin during app startup; its cost is paid at startup even if no call
  occurs and failures follow the same backoff/quarantine rules. Startup
  waits respect each caller's timeout and `AbortSignal`; a cancelled first
  caller never causes a late dispatch.
- **One process per plugin.** Calls from all windows share the sidecar
  instance, with each call and stream recording its owning window ID.
  Window close, reload/new document and navigation cancel that window's
  calls and streams (sending `cancel`/`stream-close`), but keep the sidecar
  alive if other windows or eager mode need it. The last window's close and
  app quit stop supervisors. Cross-window data isolation is the app's
  responsibility; plugins that need stricter separation can expose separate
  derived state or open another plugin package.
- **Crash detection.** The supervisor observes pipe EOF/HUP and child exit
  from its I/O and wait mechanisms on every platform. A crash fails all
  in-flight calls and open streams with `E_PLUGIN_CRASHED`, logs exit
  status, drops late frames and does not kill the runtime or other plugins.
  Calls are never retried automatically; a non-idempotent decode/encode may
  have produced output and the page decides whether to retry.
- **Restart and backoff.** Exit before `welcome` or an unexpected exit from
  `Ready` increments the crash counter and moves to `Backoff` with
  exponential delay (base 250 ms, doubling, cap 30 s, jitter). Lazy mode
  starts the next attempt when a call arrives after the delay; a call before
  then gets `E_BUSY` with `retryAfterMs`. Eager mode may schedule the retry
  itself. A generation that stays `Ready` for 60 s resets the counter. Five
  crashes within 60 s move the plugin to `Quarantined`; further calls get
  `E_BUSY`. A protocol violation or a fatal start error (missing binary,
  hash mismatch, unsupported protocol) quarantines immediately. App restart
  clears quarantine; in dev, relocking/reloading the plugin registry resets
  the supervisor after re-verifying hashes.
- **Shutdown.** App quit sends `shutdown` to every ready sidecar, stops
  dispatching, lets graceful shutdown complete within 2 s, then terminates
  the process group/job object and waits another 2 s before a forceful kill.
  Sidecars must not daemonize or detach from the process tree. Window close
  does not kill a shared sidecar until the app exits; process/thread cleanup
  is covered by leak checks in tests.
- **Cancellation propagation.** Page abort, timeout, window close/navigation,
  stream reader cancel/writer abort and call result error all propagate as
  `cancel` or `stream-close` frames and release runtime queues, page stream
  state and credit/tombstone entries. A sidecar that ignores cancel remains
  alive unless a timeout or shutdown kills it; the runtime never blocks a
  page promise waiting for the sidecar's acknowledgement.

## JS-to-native streams gap

The IPC spec implements native-to-JS pull streams but says explicitly that
JS-to-native streams are **not implemented**
([IPC](IPC.md#phase-2-implementation)). The existing byte channel carries
one request body per call up to 256 MiB. Therefore:

- **Milestone 1** supports output stream ports (`ReadableStream` results),
  whole-result `bytes`, whole-request `body: true` bodies and JSON calls.
  Operation definitions that declare input stream ports are rejected by
  `tureen plugin generate`/`tureen plugin lock`/build with a clear "JS input
  streams are not implemented yet" error (or gated by a dev feature flag).
- **Milestone 2** adds JS-to-native streams: extend the WebView bridge and
  byte-channel transport on each desktop engine to upload a `ReadableStream`
  incrementally with demand from the runtime, map it to sidecar input stream
  credit, and map page cancel/error to `stream-close`. It needs per-engine
  tests for WebKitGTK, WKWebView and WebView2 and the same no-listener rules;
  the design can use the existing custom-scheme request/response routes or
  message-channel flow control without opening a socket. This work is a
  dependency for bidirectional media operations and is scheduled explicitly
  rather than assumed.

The sidecar wire protocol defines input and output streams from day one so
adding the bridge path later does not change the package, lockfile or wire
format.

## Runtime implementation shape

The design reuses the runtime's generic pieces and adds a small plugin host.

| Area | Location (planned) | Reused or new |
|---|---|---|
| Sidecar frame codec, JSON control validation, stream/credit state machine | `runtime/src/plugins/sidecar_protocol.*` | New; no OS calls, unit/fuzz testable |
| Supervisor, process start, handshake, call/stream tables, backoff/quarantine, per-window cancellation, stderr capture | `runtime/src/plugins/sidecar_supervisor.*` | New; uses internal child-process/pipe backend and runtime main-thread post |
| Plugin registry loader and dynamic op table | `runtime/src/plugins/plugin_registry.*` | New dynamic table; reuses `ops::validate`, schema structs, JSON parser and policy engine |
| Process/pipe backend | `runtime/src/core/child_process.*` (POSIX and Windows files) | New Windows implementation; POSIX code pattern reused from the process module (which stays unchanged initially) |
| Runtime dispatch | `runtime/src/core/runtime.cpp`, `runtime.h` | Extend `check_call`, dispatch to plugin handler, own page stream queues, traces, limits and error codes |
| Asset pack plugin registry | `runtime/src/core/pack.*`, `runtime/src/apps/runtime/main.cpp`, `runtime/src/apps/devruntime/main.cpp` | Pack format 2 plugin section; v1 packs read as no plugins; dev reads CLI-verified registry |
| Manifest and lockfile | `runtime/src/core/manifest.*`, `cli/src/store.*`, new `cli/src/plugin.cpp` | Extend `plugins` parsing; lockfile v2 reader/writer and migration; package verification |
| Build/package/sign | `cli/src/build.cpp`, `cli/src/bundle.h`, `cli/src/macos_build.h` | Reuse staging patterns; add sidecar dir, colliding-safe copy, hash re-check, signing coverage |
| Operation generator | `runtime/tools/opgen.cpp`, CLI plugin commands | Reuse parser/generator; add plugin package mode, stream schema type, canonical registry output and TS/docs generation |
| Bridge/SDK | `runtime/src/js/bridge.js`, `sdk/api/src/core.ts`, SDK generation | Output stream mapping in M1; JS-to-native streaming uploads in M2; no new parallel SDK |
| Verification | `runtime/tests/sidecar/`, `runtime/tests/test_plugin*`, `runtime/fuzz/fuzz_sidecar.cpp` | Small reference sidecars in C/C++/Rust (test fixtures), unit/integration/negative tests, fuzz target |
| Tools/docs | `cli/src/inspector*`, `cli/src/commands.cpp`, `cli/inspector/` | Registry origin, plugin lifecycle/log entries, IPC/stream trace metadata, `tureen plugin` commands |

The supervisor uses a small C++ interface that both POSIX and Windows
implement; it is not a public PAL ABI. The sidecar host is part of the core
runtime (present in every profile) because apps select plugins as data and
do not build a custom runtime. Its binary size and memory cost are measured
in milestone 1.

Sketch of the core integration:

```cpp
// Planned shape; not implemented.
struct PluginOp {
  std::string name;
  ops::OpSpec spec;              // permission, scope, schemas
  std::string plugin;
  StreamSpec streams;            // ports, chunkBytes, window, timeoutMs
};

struct SidecarCall {
  uint64_t host_window;
  uint64_t sidecar_id;
  std::string op;
  std::vector<StreamState> streams;
};
```

The runtime never runs sidecar work on the main thread. A call handler
validates files and paths first, then asks `SidecarSupervisor::start_or_dispatch`
which either resolves a ready generation or attaches a waiter; results,
credits, stream chunks and crashes are posted back to the main thread. The
existing page stream endpoint pulls chunks from a bounded per-stream queue
and sends credit when a chunk is released, so the page-facing wire stays the
existing pull protocol.

## C ABI

The frozen v1 interface remains exactly as in
[`runtime/include/tureen/plugin.h`](../../runtime/include/tureen/plugin.h)
and [ADR 0011](../decisions/0011-plugin-c-abi-v1.md):

```c
#define TUREEN_PLUGIN_ABI 1

typedef struct tureen_host_api {
  uint32_t abi_version;
  uint32_t struct_size;                 // forward-compatible growth
  void *(*alloc)(void *host, size_t size, size_t align);
  void  (*free)(void *host, void *ptr, size_t size, size_t align);
  tureen_status (*emit_event)(void *host, const char *name, const uint8_t *json, size_t len);
  tureen_status (*complete)(void *host, uint64_t call_id, const uint8_t *json, size_t len);
  tureen_status (*fail)(void *host, uint64_t call_id, const char *code, const char *message);
  bool (*is_cancelled)(void *host, uint64_t call_id);
  tureen_status (*resolve_path)(void *host, uint64_t call_id, const char *path, char *out, size_t out_len);
  void (*log)(void *host, int level, const char *msg, size_t len);
  // appended only; never reordered
} tureen_host_api;

typedef struct tureen_plugin_api {
  uint32_t abi_version;
  uint32_t struct_size;
  const char *name;
  tureen_status (*init)(const tureen_host_api *host, void *host_ctx, void **plugin_state);
  tureen_status (*call)(void *plugin_state, uint64_t call_id, const char *op,
                        const uint8_t *args_json, size_t args_len);
  void (*shutdown)(void *plugin_state);
} tureen_plugin_api;

TUREEN_EXPORT const tureen_plugin_api *tureen_plugin_entry_v1(void);
```

Rules:

- **Arguments are validated by the host** against the operation definition and
  the permission is checked **before** `call` runs. Plugins receive only
  authorized, schema-valid input.
- **Paths** must be resolved through `resolve_path`, which applies scopes and
  canonicalization. Plugins that open paths directly fail review for official
  listing.
- **Ownership**: memory passed into a plugin is borrowed for the duration of the
  call; data returned through `complete` is copied by the host.
- **Threads**: `call` runs on a task-pool thread; plugins must not touch UI
  objects except through host APIs that marshal to the main thread.
- **Cancellation**: long operations poll `is_cancelled`.
- **Binary data is not part of v1.** Completion is JSON-only. A future
  additive extension is described below; v1 plugins never need to implement
  it.

### C++ plugins

There is no stable C++ ABI across compilers and standard libraries. C++ plugins
expose the C entry point and keep C++ types internal. A header-only C++ helper
(`tureen/plugin.hpp`) wraps the C ABI with RAII and `std::span`; it is
compiled into the plugin, never across the boundary.

### Zig plugins

A Zig package exposes `tureen_plugin_entry_v1` with `export fn` and uses a
Zig-native wrapper (`tureen.plugin`) generated from the operation definitions.

### ABI stability

- ABI version increments only for breaking changes; new host functions are
  appended and detected with `struct_size`.
- A runtime supports the current ABI and the previous one for at least one
  major version.
- The ABI is tested by compiling reference plugins in C, C++ and Zig against
  every runtime release in CI.
- `runtime/include/tureen/plugin.h` is untouched by the sidecar work. No
  sidecar feature requires a v1 plugin change.

### Future binary extension (C ABI v2, illustrative)

Only after sidecars are validated with real workloads should an in-process
loader and binary extension be designed. The expected shape is additive:

- Keep `tureen_plugin_entry_v1` and both v1 structs byte-identical. Add a new
  exported symbol `tureen_plugin_entry_v2` returning a v2 structure whose
  prefix is the v1 fields and whose suffix appends stream/callback pointers.
  The host checks `struct_size` before touching any appended field.
- Append host callbacks for stream frames, credits, stream close and
  completion with bytes, using explicit length-checked buffers copied by the
  host, cancellation polling and the same credit/limit rules as the sidecar
  protocol. No pointer into JS memory and no shared mutable object crosses.
- Reuse the same operation declarations, stream port schema, policy checks
  and inspector traces as sidecars, so an operation moves between sidecar and
  in-process implementations without changing its TS binding.
- The exact v2 layout, entry-point negotiation and loader lifecycle need
  their own ADR and security review; nothing here authorizes implementing
  them now.

Illustrative only:

```c
/* Not a frozen header; future ADR decides names, ownership and error rules. */
typedef struct tureen_host_api_v2 {
  tureen_host_api v1;  /* byte-identical prefix */
  tureen_status (*stream_write)(void *host, uint64_t call_id, uint32_t port,
                                const uint8_t *data, size_t len, bool last);
  tureen_status (*stream_credit)(void *host, uint64_t call_id, uint32_t port, uint32_t chunks);
  tureen_status (*stream_close)(void *host, uint64_t call_id, uint32_t port, const char *code);
} tureen_host_api_v2;
```

## Linking model

The existing in-process linking model from
[ADR 0007](../decisions/0007-module-selection.md) remains the plan for
trusted native plugins: prebuilt shared libraries per target, hash verified
before loading, nothing loaded unless the manifest lists it, and signed
together with the app where the platform signs code. That loader is **not
implemented**, and this design keeps it disabled until its own phase.

Sidecar extensions use the staged executable model instead: package binary
per target, lockfile hash, runtime BLAKE3 verification before spawn, staged
under the executable directory and covered by platform signing. They do not
require matching the runtime compiler or C ABI. Dev mode loads verified
package binaries rather than compiling native code inside `tureen dev`.

## Trust and validation

- Sidecars and in-process plugins run with the app's user privileges.
  Canonical path checks protect page capabilities from a buggy plugin
  interface; they are not a sandbox against malicious native code. Real
  sandboxing needs platform APIs and is out of scope.
- A page cannot start, stop or pass arguments to a sidecar directly. It can
  only call registered operations with authorized permissions/scopes.
- Installing a plugin declares code in `tureen.json` and pins it in
  `tureen.lock`. `tureen plugin lock`/`verify`, `tureen doctor` and build
  report name, version, license, hashes, targets and permissions. A future
  registry listing adds signatures and provenance checks; local packages are
  trusted by the developer's repo and lock just like local source.
- The host-bound protocol surface is intentionally small: results, declared
  events, stream framing/credit/close, stderr logs. Sidecars cannot invoke
  arbitrary host operations, resolve paths outside validated operation
  arguments, or register operations/permissions/events dynamically.
- Protocol parsers treat every sidecar frame as untrusted input: length caps
  before allocation, checked arithmetic, strict UTF-8/JSON, bounded depth,
  stream/credit state machines, no recursion without limits, and fuzzing.

## Implementation plan

Milestones are sequential; each has explicit gates. No runtime or production
code is added by this design PR.

### Milestone 1: Package model, operation registry and POSIX sidecar host

Scope:

- `tureen.json` `plugins` parsing and validation; `tureen-plugin.json` and
  plugin ops validation; lockfile v2 reader/writer with v1→v2 rules and
  migration tests; `tureen plugin lock|verify|list|generate`; `.tpak` format
  2 plugin registry; canonical registry generation from the shared parser;
  generated TS bindings and docs for plugin ops.
- Sidecar protocol codec, supervisor lifecycle (lazy start, optional eager,
  handshake, calls, cancel/timeout, output streams, one-shot body/bytes,
  events, stderr logs, crash/backoff/quarantine, shutdown) on Linux/macOS
  POSIX pipes; dynamic op registry and `check_call` integration; runtime
  BLAKE3 verification of staged binaries; bridge mapping for output streams
  (`ReadableStream`) and existing one-shot body/bytes.
- CLI/inspector: plugin operations in schemas/permissions/doctor, lifecycle
  logs, IPC/stream traces with plugin origin and generation, event schema
  validation.

Tests and gates:

- Unit/property tests for frame encode/decode, control message shape, stream
  credit accounting, call/stream state machines, backoff/quarantine and
  lockfile v1/v2 parsing/migration. New `fuzz_sidecar` target runs in CI with
  ASan/UBSan like the IPC envelope fuzzer.
- Reference fixture sidecars (C or C++ and one scripting/compiled language in
  CI) implementing JSON ops, output stream, body/bytes echo, event, cancel,
  crash, hang, protocol violation and stderr noise. Tests call them through
  the real runtime and fake PAL as well as CLI.
- Security/negative tests: calls denied by permission, scope and path
  canonicalisation before spawn; unknown/duplicate/colliding ops rejected at
  build/load; sidecar cannot emit undeclared events or spoof results; invalid
  UTF-8/JSON/keys; oversize frames rejected before allocation; reserved
  header bits; sequence gaps; credit overrun; unknown call/stream IDs;
  duplicate results; late results/events after cancel; result schema
  mismatch; stdout garbage; hash/lock mismatch before spawn; no listener
  sockets in production tests; sidecar crash leaves runtime/windows alive and
  cleans up tasks/streams/processes; window close/navigation cancels only
  that window's work; shutdown leaves no orphans.
- Gate: Linux **VERIFIED** by CI self-tests and sanitizer runs. macOS shares
  the POSIX code; CI unit tests or a hosted macOS run may cover it, otherwise
  it stays **UNVERIFIED** and is marked as such in examples/results. Windows
  protocol codec unit tests can run under the existing cross/Wine setup, but
  the Windows supervisor is milestone 3.
- Gate: release binary size and idle memory delta are measured and reported;
  no new listeners; existing operation/SDK/docs generation drift check stays
  green.

### Milestone 2: JS-to-native streams (bidirectional data plane)

Scope:

- Bridge and byte-channel changes for streaming uploads with backpressure on
  WebKitGTK, WKWebView and WebView2; SDK `ReadableStream` input parameters
  and cancel/error propagation; sidecar input stream credits; operation
  definitions with input stream ports enabled.
- Remove the M1 input-stream restriction (or replace it with a feature gate);
  update generated bindings/docs and tests for upload cancellation and
  partial consume.

Tests and gates:

- Page uploads larger than memory budget through a sidecar input stream to a
  sink; slow sidecar backpressures page pull; page cancel/error closes the
  stream and releases credits; sidecar error/cancel aborts the upload with one
  terminal outcome; window/navigation cancels upload; engine tests on all
  three desktop WebViews with raw binary bytes including CR/LF/NUL/0x1A; no
  sockets and no unbounded buffering.
- Gate: Linux **VERIFIED**; macOS/Windows desktop engine checks run on the
  repository's hosted runners where available, otherwise reported with their
  exact status.

### Milestone 3: Windows sidecar backend and packaging/signing gate

Scope:

- Windows process/pipe backend: `CreateProcessW`, explicit env block,
  restricted handle inheritance (`STARTUPINFOEX`), binary-mode pipes,
  dedicated reader/writer threads, Job Object kill-on-close and crash
  detection. No shell, no `PATH` resolution, no `process.setProgramOverride`.
- Windows staging of `.exe` sidecars, lock/hash verification, signing hook
  contract for nested executables, macOS codesign/notarization coverage for
  staged binaries and `--sign-command` multi-file support, Linux mode
  preservation.

Tests and gates:

- Windows hosted-runner and/or cross/Wine tests: handshake, JSON call,
  output stream with binary patterns unchanged (CRLF/0x1A), body echo,
  cancellation/timeout/crash/job-object kill (no orphan process), lock/hash
  mismatch refusal, quarantine, limits; build/stage/sign tests with a fake
  signer checking every nested binary is passed and signed before packaging.
- Gate: Windows supervisor and staging **VERIFIED** on a Windows runner
  before sidecars are described as portable or included in a 1.0 claim. The
  existing `process` module Windows gap is documented separately; the new
  backend may later be reused to fill it, but that is not required here.

### Milestone 4: Media-scale benchmark and hardening

- Add a reproducible benchmark under
  [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md) with a reference media
  sidecar that decodes/analyses synthetic frames and streams raw frames to a
  slow or fast consumer, plus compressed upload and audio chunks. Measure
  throughput (MiB/s), latency percentiles, CPU, copies, runtime/sidecar
  memory, backpressure behavior, cancellation latency and crash recovery time
  for 1080p and 4K RGBA frame sizes with chunk sizes 64 KiB–1 MiB and windows
  4–16. Report both Linux and other runners where available; do not compare
  against another project without a protocol report.
- Hardening: continuous fuzzing of protocol codec and control envelopes,
  adversarial depth/size/state tests, long-running soak with repeated
  spawn/crash/cancel, leak checks, sanitizer builds, and review of the
  security-sensitive parser and lifecycle paths.

### Benchmark and acceptance gates

Correctness gates (hard, before any release claim):

- Every call ends in exactly one terminal outcome under cancel, timeout,
  window close, crash and protocol violation; every stream closes or errors
  once; cancellation releases credits, queues and tombstones.
- Runtime buffered memory per plugin stays within the documented credit/window
  and 64 MiB caps under a stalled consumer or stalled sidecar; no unbounded
  queue grows under slow readers/writers.
- No sidecar outlives app quit; crash or quarantine of one plugin never stops
  other plugins, windows or core modules; no listeners are opened by release
  apps.
- All negative/protocol tests and fuzz runs pass; lock/hash/signature checks
  refuse unverified or changed bytes.

Media-scale performance gate (hypothesis to measure, mark **UNVERIFIED**
until a benchmark report exists):

- Stream raw 1080p RGBA frames (about 8.3 MB per 1920×1080 frame) and
  compressed video with bounded memory and sustained backpressure; record
  whether one stream reaches at least 1080p30 raw-frame throughput on the
  reference builder and whether 4K uses chunk/window settings that keep
  copies/syscalls practical. Set the final numeric acceptance target from
  the first recorded baseline rather than inventing a comparative claim.
- Crash recovery is observable and bounded by the backoff policy; cancel
  latency during a stalled stream is bounded by the cancel path (report the
  measured value).

## Out of scope

- Native surface/texture and GPU frame handoff APIs (separate work item).
- Shared memory or zero-copy buffers across processes.
- OS sandboxing, per-plugin filesystem/network restriction, cgroup/Job
  Object memory limits and privilege reduction.
- In-process native plugin loader, operation discovery from shared libraries
  and C ABI v2 implementation.
- Registry package downloads, plugin marketplace, signed registry packages
  and store GC artifacts for plugins (the lockfile/package shape is ready
  for them later).
- Mobile sidecars (iOS spawning is not allowed; Android is not implemented).
- Compiling plugin native code inside `tureen dev` or `tureen build`;
  authors use their own toolchain and run `tureen plugin lock`.
- Hot-swapping a sidecar binary with in-flight calls; dev relock restarts on
  the next call and cancels old work.
- Binary stdio or a Windows backend for the existing `process` module (may
  reuse the new child-process code later).
- The video editor and WebCodecs/WebGL2 preview implementation.

## Open questions

1. **Event permission model.** Should a plugin event be authorized only by
   the active call's permission (proposed), or should declaring/listening to
   an event require a separate `media:events`-style permission? Call-scoped
   events are simpler and avoid an unauthenticated side channel; app-global
   events may be wanted later.
2. **Default caps.** One process per plugin, 8 plugins per app, 64 streams
   per plugin and a 64 MiB per-plugin buffer cap are proposals. Should apps
   or `tureen.json` configure limits in v1, or should limits stay runtime
   constants until measurements exist?
3. **Release registry payload.** Baking the canonical plugin registry into
   `.tpak` format 2 is the proposed integrity path; an alternative is a
   signed sidecar metadata file next to the executable. Format 2 keeps the
   app payload self-contained but changes the pack format.
4. **Explicit lock step vs dev auto-lock.** This design requires
   `tureen plugin lock` after local binary changes, including in dev. Auto
   relocking on a dev watched file would be faster to iterate but weakens the
   "lock is authoritative" rule; confirm explicit locking is acceptable.
5. **`eager` startup field.** The design allows `"start": "eager"` next to
   `"path"` in `tureen.json`. If eager start is not needed for the first
   milestone, the key can be deferred or kept as the only extra plugin key.
6. **Signing hook shape.** Extending `tureen build --sign-command` from one
   target path to a list of nested executables changes a public CLI contract;
   prefer an argument/list environment convention or repeated invocations?
7. **Reference helper libraries.** Which official sidecar helper languages
   ship with the first milestone (for example C, Rust, TypeScript/Node and
   Python thin helpers), and where do they live and get released relative to
   the CLI? The wire protocol is normative either way.
8. **`tureen.lock` target pinning.** Pinning all declared targets in one
   lock keeps package identity stable across hosts; if teams commit
   per-target binary hashes for large binaries, they may want an optional
   target filter. Confirm keeping all declared targets in v2.

## Migration from Tauri plugins

The existing Tauri migration mapping remains: official Tauri plugins map to
Tureen modules where equivalents exist, and custom Rust commands map to SDK
operations, a native extension or a process sidecar. `tureen migrate`
continues to convert `Command::new_sidecar` and `bundle.externalBin` into a
`modules.process.commands` skeleton because a Tauri sidecar does not speak the
Tureen sidecar protocol. A developer porting such a backend to a sidecar
extension wraps it with the protocol and moves it to `plugins/<name>/` with a
`tureen-plugin.json`; the migrator can add a report note pointing to this
document once the sidecar tooling exists.
