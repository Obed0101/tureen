# Plugin System

Status: **Draft**.

## Goals

- Let advanced developers add native capabilities in Zig, C, C++, Objective-C,
  Swift (through C), Kotlin/Java (Android) or Rust (through C) without forking
  the runtime.
- Keep plugins under the same permission model as official modules.
- Keep conventional apps toolchain-free: a published plugin ships prebuilt
  binaries per target.
- Provide a stable, versioned C ABI so plugins compiled for runtime 1.x keep
  working across 1.y.

## Plugin kinds

| Kind | Runs in | Language | When to use |
|---|---|---|---|
| **JS plugin** | WebView | TypeScript | Pure frontend helpers composing existing operations |
| **Native plugin** | Runtime process | Anything exporting the C ABI | Fast access to OS APIs or native libraries |
| **Sidecar** | Separate process | Any language | Heavy or crash-prone work, existing CLIs, Python/Node/Go backends |

Official modules (`fs`, `dialog`, …) are native plugins that happen to be
maintained in this repository and statically linked into profiles.

## Package layout

```text
tureen-plugin-serialport/
├── tureen-plugin.json        ← manifest
├── js/                       ← generated TS bindings + docs
├── ops/                      ← operation definitions (same format as core)
├── permissions/              ← permission sets and default scopes
├── src/                      ← native sources (optional in published packages)
└── prebuilt/
    ├── macos-arm64/libserialport_plugin.a   (or .dylib, decided by E4)
    ├── windows-x64/serialport_plugin.lib
    └── linux-x64/libserialport_plugin.a
```

Manifest:

```jsonc
{
  "name": "serialport",
  "version": "1.2.0",
  "abi": 1,
  "minRuntime": "1.0.0",
  "targets": ["macos-arm64", "macos-x64", "windows-x64", "linux-x64"],
  "permissions": ["serialport:list", "serialport:open"],
  "hashes": { "prebuilt/macos-arm64/libserialport_plugin.a": "blake3:…" },
  "license": "MIT",
  "sbom": "sbom.cdx.json"
}
```

## C ABI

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

## Linking model

Plugins are prebuilt per target and loaded as shared libraries in release and
dev runtimes ([ADR 0007](../decisions/0007-module-selection.md)). The app
manifest lists each library with its hash; the runtime verifies the hash
before loading and loads nothing else. Release apps with plugins therefore
ship more than one file, signed together where the platform signs code. Dev
runtimes can swap a plugin without restarting the session where the OS
allows it.

## Sidecars

- Declared in the manifest with per-target binaries and an allowlisted
  argument schema.
- Speak a length-prefixed JSON (or binary) protocol over stdio, reusing the
  IPC envelope, so sidecar operations appear in the same registry, permission
  model and inspector traces.
- Lifecycle: started on first use or at app start, restarted with backoff,
  terminated with the app.
- A Node, Bun, Deno or Python backend is a sidecar. Tureen does not embed a
  JavaScript runtime in the core. An optional embedded lightweight JS engine
  module for background logic remains a research question with its own
  experiment (size, startup, security) before any commitment.

## Native surfaces and frame producers

[NATIVE_SURFACES](NATIVE_SURFACES.md) defines a built-in optional
`surface` module for presenting native frames inside a window below its
WebView document layer. The control plane, PAL interface and core manager
are implemented as an experimental presentation-only slice; **no app can
supply its own frames until producer integration**. Keep the boundaries
separate:

- **Presentation is runtime-owned.** The built-in module and PAL own the
  native view/layer, geometry, clipping, z-order, input invariant (DOM stays
  on top) and lifecycle. Plugins and sidecars do not attach views or widgets
  to Tureen windows.
- **Control plane.** Surface operations are ordinary registry operations
  with permissions and window scopes, not plugin ABI calls.
- **Frame data plane.** The first slice has a trusted in-process CPU sink
  and a dev-only test producer only. Sidecars cannot own window views; after
  producer integration they feed frames through the sidecar binary data
  plane (CPU or shared-memory frames first; OS-handle transport only if the
  extensions design adds one), or send encoded streams to WebCodecs for the
  DOM baseline. Do not define a second sidecar transport in the surface
  module; coordinate frame header/backpressure/cancellation semantics with
  extensions early. GPU handle import is post-1.0.
- **ABI v1 stays frozen.** An in-process plugin drawable or GPU handle import
  requires an additive future v2 entry or appended host callbacks, designed
  with the plugin loader and the sidecar-first extensions work. The surface
  module must not change v1 structs or offsets.

## Trust and validation

- Plugins run with the app's privileges. Tureen cannot sandbox native code in
  the same process; the manifest makes this explicit.
- `tureen add <plugin>` shows the plugin's permissions, license, hashes and
  publisher before installing, and records hashes in `tureen.lock`.
- Official registry listing requires: published sources, reproducible prebuilt
  binaries from CI, SBOM, signature, and passing the ABI and fuzz test kit.
- Sidecars are the recommended isolation boundary for untrusted or crash-prone
  code.

## Migration from Tauri plugins

Tauri plugins written in Rust can be wrapped as Tureen native plugins by
exporting the C ABI from a Rust `cdylib`/`staticlib`, or run as sidecars. A
compatibility shim for popular official Tauri plugins' JS APIs is described in
[FEATURE_PARITY](../product/FEATURE_PARITY.md#migration).
