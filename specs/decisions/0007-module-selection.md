# 0007. Module selection mechanism

- Status: **Accepted** (2026-12-10)
- Date: 2026-12-10

## Context

Unused native code must not ship
([ARCHITECTURE](../core/ARCHITECTURE.md#module-selection)). Apps do not
compile the runtime ([ADR 0003](0003-prebuilt-runtime-host.md)), so module
selection must work with prebuilt binaries. Third-party plugins are prebuilt
per target too ([PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#linking-model)).
The runtime is hardened C++ with C ABI boundaries
([ADR 0004](0004-runtime-language.md)).

## Options considered

1. **Profiles**: prebuilt runtimes for `minimal`, `standard` and `full`.
2. **Link kit**: prebuilt objects per module, linked for the exact module
   set at `tureen build`.
3. **Loadable modules**: the minimal runtime plus one shared library per
   module, loaded at startup.

## Evidence

Experiment E4 on Linux x64 built a core and nine thin modules three times
(Zig, Rust, C++) with each mechanism and checked every variant with the same
page ([E4 results](../../experiments/phase1/e4/RESULTS.md)). C++ numbers,
VERIFIED for this prototype:

| Mechanism | `minimal` xz KiB | `standard` xz KiB | `full` xz KiB | Module init (median) |
|---|---:|---:|---:|---:|
| Profile | 8 | 12 | 514 | 3–7 µs |
| Link kit | 8 | 13 | 515 | 5–8 µs |
| Loadable modules | 8 | 24 (7 files) | 532 (10 files) | 0.7–1.1 ms |

- The six `standard` modules add 4 KiB to the C++ profile. SQLite is about
  500 KiB of `full`.
- The C++ link kit works with the system C++ driver on Linux, but still
  needs a toolchain on the developer's machine. Windows and macOS linkers
  were not tested.
- Loadable modules cost about 0.1 ms each at startup and one more file to
  sign and verify each.

## Decision

1. **Built-in modules ship as profiles.** Tureen publishes prebuilt
   `minimal`, `standard` and `full` runtimes per target. Large third-party C
   libraries (SQLite and similar) stay out of `standard`; `full` includes
   them.
2. **Third-party plugins are loadable shared libraries**, in release and
   dev runtimes. Each library is listed with its hash in the app manifest,
   verified before loading, and signed with the app where the platform
   signs code. The runtime loads only libraries the manifest lists.
3. **No link kit in 0.x.** It saves at most a few KiB over a profile for
   thin modules and needs a toolchain, which ADR 0003 avoids. Reconsider it
   if a measured profile carries more than 10% unused code for real apps, or
   if plugin loading cost or file count becomes a problem.
4. Static modules register through a linker section of **pointers** to
   their entries, kept with `retain`/`used` (E4 showed that a section of
   structs can have gaps).

## Consequences

- No compiler is needed for apps with or without plugins.
- An app with plugins ships more than one file. Packaging, signing and
  update tooling must handle plugin libraries per platform (Phase 5 for
  desktop, Phase 7 for mobile). Loading signed embedded libraries on iOS
  and Android is UNVERIFIED in this project.
- Three runtime builds per target and flavor must be built, signed and
  stored.
- [ARCHITECTURE](../core/ARCHITECTURE.md#module-selection),
  [PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#linking-model) and
  [RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#artifacts) follow
  this decision.
