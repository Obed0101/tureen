# 0017. Sidecar-first native extensions

- Status: **Accepted** (2026-12-15)
- Date: 2026-12-15

## Context

Tureen's model is **the app is data; the runtime is a prebuilt host**
([ADR 0003](0003-prebuilt-runtime-host.md)). Native code must stay optional
and must not fork the runtime or make conventional apps compile native code.

The repository has four overlapping pieces today:

- A frozen native plugin C ABI v1 in
  [`runtime/include/tureen/plugin.h`](../../runtime/include/tureen/plugin.h)
  and [ADR 0011](0011-plugin-c-abi-v1.md). There is no plugin discovery or
  loader. `tureen.json` accepts a `plugins` object and ignores it, and the
  dev runtime refuses a manifest with plugins
  ([`devruntime/main.cpp`](../../runtime/apps/devruntime/main.cpp)).
- A draft [plugin system](../core/PLUGIN_SYSTEM.md) that distinguishes JS
  plugins, in-process native plugins and sidecar processes. It sketches a
  package format, a C ABI and sidecars, but no sidecar wire protocol,
  operation model or lifecycle.
- Partial sidecar support through `bundle.externalBin` and
  `modules.process.commands`. The `process` module is POSIX-only, accepts
  text stdin, decodes stdout as UTF-8 for `process.output` events and caps
  captured output at 16 MiB
  ([`process_module.cpp`](../../runtime/src/modules/process_module.cpp)). It
  has no binary protocol, stream backpressure, supervisor or restart policy.
  Windows `process` operations return `E_UNSUPPORTED`.
- An IPC bridge ([IPC](../core/IPC.md)) with JSON calls and events, one
  binary request body per call, a one-shot binary reply on the byte channel,
  and credit-based native-to-JS streams (4 × 64 KiB by default). JS-to-native
  streams are **not implemented**. Plugin completion is JSON-only. The
  platform abstraction has no native surface or texture API.

The security model is explicit: in-process native code runs with the app's
privileges and is not sandboxed; plugins are pinned by hashes in the lockfile
and registry packages are meant to be signed
([SECURITY_MODEL](../security/SECURITY_MODEL.md), [SECURITY_MODEL: plugins](../security/SECURITY_MODEL.md#integrity)).
Sidecars are the recommended boundary for heavy or crash-prone work, but the
current process module is a command runner, not an extension host.

The motivating workload is a video editor that needs a native media engine
for decoding, encoding and analysis. Preview uses WebGL2/WebCodecs in the
WebView. The extension has to move compressed and raw frames and audio with
backpressure, support cancellation during long jobs, and contain crashes
without taking the editor's runtime down. The design must stay general: media
is the stress case, not a special case.

## Options considered

1. **In-process native plugins first.** Build the C ABI loader, discovery,
   package format and binary streams in the runtime process. Lowest call
   latency and direct access to runtime objects, but a plugin memory-safety
   bug can corrupt or crash the runtime, plugin code must match the runtime's
   C ABI and compiler/platform rules, and every language needs a C shim. The
   binary data plane would need a new C ABI version and new ownership rules
   before any plugin exists.
2. **Sidecars only, with a private untyped RPC.** Reuse `externalBin` and
   the process module, and let each sidecar define its own JSON/stdio
   protocol. Fast to prototype, but produces a parallel untyped bridge:
   operations bypass the operation registry, argument schemas and policy
   engine; the SDK has no types; the inspector cannot trace calls; every
   sidecar invents framing and backpressure.
3. **Sidecar-first with one shared operation model and one binary data
   plane.** Sidecars are the default native extension. Their operations are
   declared with the same JSON definitions as core operations, pass the same
   host-side validation and permission checks, generate the same TypeScript
   surface and appear in the same CLI and inspector. A framed protocol over
   anonymous pipes provides correlated calls, events, cancellation and
   bidirectional credit-based byte streams. In-process plugins stay possible
   later through the frozen v1 ABI plus a future additive binary extension,
   but they are not the first implementation.
4. **Local sockets or HTTP for sidecars.** Familiar streaming APIs, but
   production would need a listening endpoint or named socket; `localhost`
   listeners are rejected by the architecture and security model, and port
   binding fails in some sandboxes and enterprise policies. Anonymous
   inherited pipes give private, one-peer channels without authentication
   tokens or listeners.
5. **Shared memory or GPU frame handoff now.** Would reduce copies for raw
   frames, but needs platform surface/texture APIs, cross-process memory
   ownership and a new security model. It is a separate future work item.

## Decision

1. **Sidecars are the default native extension mechanism.** A native
   extension is a package with a `tureen-plugin.json` manifest, one
   operation definition file (`ops/<name>.json`) using the shared schema,
   and per-target executables. It runs as a separate process launched by the runtime
   supervisor, never through `process.spawn` or a shell. The supervisor uses
   inherited anonymous pipes on every desktop platform: stdin/stdout on
   POSIX and explicit inherited pipe handles with `CreateProcessW` on
   Windows. Production opens no listening socket. This is **not an OS
   sandbox**: sidecars run with the user's privileges; they isolate crashes
   and memory faults from the runtime process, not file or network access.
2. **Existing process commands remain a separate API.** `bundle.externalBin`
   and `modules.process.commands` keep their meaning for app-controlled
   commands such as an ffmpeg export tool. Sidecar extensions have their own
   manifest entry, package, protocol, supervisor and lifecycle. Build staging
   logic and executable resolution rules are reused; `process.*` permissions
   and `process.setProgramOverride` do not apply to sidecar binaries.
3. **One operation model for core operations, sidecars and future in-process
   plugins.** Plugin operations use the same JSON definitions as
   `runtime/ops/*.json` (the subset from
   [ADR 0008](0008-operation-definitions.md)) with plugin-namespaced names,
   permissions, scopes, events and results. They add stream properties
   (`type: "stream"`), stream tuning (`streamChunkBytes`, `streamWindow`,
   `timeoutMs`) and an optional path-scope `acceptsUserGrants` opt-in for
   existing `fs` dialog/drop grants. The CLI validates and canonicalises them at lock/build time;
   development loads definitions from the hash-verified package, releases
   bake the canonical table into the app payload. The runtime loads that
   table into its registry and applies the same platform, permission, schema,
   scope, path-canonicalisation and app-authorizer checks before dispatch.
   The runtime never registers operations, permissions, scopes or events
   from a sidecar message. TypeScript bindings, docs, CLI schemas and
   inspector traces come from the same definitions.
4. **Binary data plane over a framed sidecar protocol.** Every message is a
   16-byte little-endian header followed by a bounded payload: JSON control
   frames or raw binary chunk frames. Control messages correlate calls,
   results, cancellation, events, stream credit and stream close/error.
   Streams are unidirectional and credit-based in both directions with fixed
   per-stream `chunkBytes` and window limits, one terminal outcome per call
   and per stream, and strict validation of framing, UTF-8, JSON, identifiers
   and sequencing before allocation or dispatch. Binary bytes are never
   base64 or JSON-encoded. JS sees single request bodies as
   `ArrayBuffer`/`Blob`/typed arrays, results as `Uint8Array`, output streams
   as `ReadableStream<Uint8Array>`, and input streams (later phase) as
   `ReadableStream<Uint8Array>` or bytes. No raw pointers or shared mutable
   JS objects cross the boundary. The protocol reuses IPC envelope semantics
   conceptually, not the WebView HTTP byte-channel implementation.
5. **Explicit sidecar lifecycle and call-context lifetime.** One supervisor
   per plugin, one process per plugin instance. Lazy start by default;
   optional `"start": "eager"` opt-in. Shared start coalesces first callers;
   call timeout and `AbortSignal` settle the page promise exactly once,
   including during startup. A call context owns its streams and events: a
   successful result may leave output streams open in a live Streaming
   context, events remain valid until that context closes, and an error,
   cancel, timeout, crash or protocol violation aborts all open streams so
   no stream survives a failed or cancelled call. A crash fails that
   plugin's Active calls and open streams with `E_PLUGIN_CRASHED` (resolved
   promises stay resolved), leaves other plugins, modules and windows alive,
   restarts with bounded exponential backoff and quarantines repeated or
   protocol-failing plugins. Window close or navigation cancels that
   window's calls and streams without killing a sidecar still used by
   another window. App quit shuts down gracefully, then terminates the
   process group or Windows job object. Limits cover processes, calls,
   streams, frame sizes, buffered bytes, log rate and handshake/call/stream
   timeouts.
6. **Strict manifest, lockfile v2 and verified staging.** `tureen.json`
   `plugins` is an object map from plugin name to a local package directory:
   `"plugins": { "media": { "path": "plugins/media", "start": "lazy" } }`.
   Unknown keys are errors. `tureen.lock` gains `lockfileVersion: 2` with a
   `plugins` array pinning the package manifest hash, the op-definition
   file and every target binary by size and BLAKE3. Version 1 runtime-only
   locks stay readable as zero plugins; the next write upgrades to version
   2; newer or unknown versions and unknown fields are refused. Builds and
   development require lock matches, stage the selected target binary under
   the runtime executable directory, and the runtime verifies its BLAKE3
   hash before spawning. Windows packaging and a Windows supervisor backend
   are a required gate before sidecars are called portable or 1.0.
7. **C ABI v1 stays frozen.** `runtime/include/tureen/plugin.h` and
   [ADR 0011](0011-plugin-c-abi-v1.md) do not change. No plugin loader is
   added by this decision. Binary stream completion and any in-process
   loader are future work after sidecar validation; they will use a new
   `tureen_plugin_entry_v2` symbol with an appended structure and new
   callbacks, optional advance notice in a separate ADR, while v1 entry
   points and field offsets stay byte-identical.
8. **Sidecar host services are minimal.** A sidecar can return call results,
   emit declared events tied to a live call context, exchange stream data
   and write bounded log lines to stderr. It cannot call arbitrary host
   operations. Path arguments are resolved, canonicalised and scope-checked
   by the runtime before dispatch. A plugin path scope may opt into existing
   `fs:read`/`fs:write` dialog/drop user grants with
   `acceptsUserGrants`, while still requiring the plugin permission, the
   accepted `fs` permission, both deny-rule sets and existing grant
   revocation/window rules. v1 sends canonical paths, not opened file
   descriptors or handles; the sidecar opens them later, so a check-to-open
   TOCTOU race remains and must be documented, with safe-open semantics
   recommended in helpers. These checks protect the page's capabilities from
   a buggy sidecar use of paths, not the host from a malicious sidecar,
   which already has the user's OS privileges.
9. **Phased delivery with explicit gates.** The implementation plan in
   [PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#implementation-plan) starts with
   the package/operation model and POSIX native-to-JS streams plus one-shot
   request bodies (Linux verified; macOS shares the POSIX path and is
   reported per this repository's evidence rules), then adds JS-to-native
   streams as a separate bridge milestone, then the Windows backend,
   packaging and signing gate, then a media-scale frame benchmark and
   hardening. Native surfaces/GPU handoff, shared memory, OS sandboxing,
   registry downloads, mobile sidecars and the in-process plugin loader are
   out of scope.

## Consequences

- Apps with transport, media or analysis backends can ship native code
  without forking the runtime, and a backend crash does not take down the
  editor window. Plugin authors can use any language that produces a native
  executable.
- Sidecars add a process, pipes and copies. Small-call latency is higher
  than an in-process call; the design accepts that for isolation and does
  not claim a performance advantage over other frameworks without a
  benchmark under [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md).
- `tureen.lock` version 2 is a public format change. Older CLIs reject it
  rather than silently dropping plugin pins; migration is one-way.
- The release runtime gains a supervisor, protocol parser and BLAKE3
  verification. The parser and state machines must be fuzzed and tested like
  the IPC bridge; binary size cost is measured in the first milestone.
- Sidecars are trusted native code in the threat model. Canonical path
  checks and capabilities constrain what a page can ask a plugin to do, but
  a malicious sidecar can still read and write anything the user can. Real
  privilege reduction needs OS sandbox integration and is **not implemented**
  and out of scope here. Mobile sidecars are **not implemented**: iOS does
  not allow spawning child processes, and Android needs separate packaging
  and lifecycle work.
- Now every new window/HTTP-like operation has one obvious extension path
  with typed bindings, policy enforcement and inspector visibility instead
  of a parallel untyped bridge.
- Existing `bundle.externalBin` migrations keep working. A Tauri sidecar
  that speaks its own CLI protocol remains a `process` command until it is
  ported to a Tureen sidecar package.

## Evidence

- Existing plugin header, C ABI decision and draft plugin system are
  **VERIFIED** by reading the repository files linked above. Plugin discovery
  and loading are **not implemented**.
- Existing IPC native-to-JS credit streams and missing JS-to-native streams
  are **VERIFIED** by [IPC](../core/IPC.md#phase-2-implementation) and the
  runtime tests. Sidecar framing, supervisor, binary streams, package
  locking and op-table verification are **not implemented**.
- Existing `process` POSIX-only status is **VERIFIED** by
  [SECURITY_MODEL](../security/SECURITY_MODEL.md#phase-6-implementation),
  [API_DESIGN](../core/API_DESIGN.md#configuration) and the Windows results
  ([runtime/RESULTS.md](../../runtime/RESULTS.md#windows-native-hosted-runner)).
- No performance claim is made. Throughput, memory and crash-recovery gates
  require the media-scale benchmark described in
  [PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#benchmark-and-acceptance-gates)
  and are **UNVERIFIED** until a report is linked.
