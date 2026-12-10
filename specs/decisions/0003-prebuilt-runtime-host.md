# 0003. Prebuilt runtime as a host; the app is data

- Status: Accepted
- Date: 2026-12-08

## Context

The dominant development costs reported by Tauri users are native compile
times and per-project build directories of several gigabytes
([TAURI_COMMUNITY_ANALYSIS](../research/TAURI_COMMUNITY_ANALYSIS.md)). Most
apps use only common native capabilities and never change the native layer.

## Options considered

1. Compile a native binary per app (Tauri, Wails).
2. **Prebuilt, signed runtime per target and profile that loads a packaged
   app** (Neutralinojs and Electrobun take related approaches).
3. Ship a full browser engine (Electron).

## Decision

Tureen ships prebuilt runtimes. An app is a package of frontend assets plus a
manifest (`tureen.json`) and lockfile. Building an app is bundling and
packaging, not compiling. Runtimes are stored once per machine in a global
content-addressed store. Native code is opt-in through plugins with a C ABI
or sidecars ([ARCHITECTURE](../core/ARCHITECTURE.md),
[RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md)).

## Consequences

- No compiler needed for conventional apps; build time is dominated by Vite.
- App-specific backend logic moves to TypeScript, plugins or sidecars; apps
  with heavy custom native code gain less.
- The runtime must be modular enough that unused modules do not ship
  (decided in [ADR 0007](0007-module-selection.md): profiles for built-in
  modules, shared libraries for plugins).
- The plugin ABI becomes a compatibility commitment.
- Runtime distribution requires signing infrastructure and a CDN or release
  hosting.

## Evidence

To be produced by the storage and build benchmarks
([BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md)).
