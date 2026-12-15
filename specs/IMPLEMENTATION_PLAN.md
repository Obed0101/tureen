# Implementation Plan

Status: **Draft** (progress per phase in the [roadmap](../ROADMAP.md), 2026-12-10). Phases are ordered by dependency and
risk. Each phase ends with an **acceptance contract**: the listed evidence
must exist in the repository (tests, reports, ADRs) before the next phase is
declared started. Dates are deliberately absent until Phase 1 measurements
exist.

Priorities used across specs: **P0** MVP, **P1** 1.0, **P2** after 1.0 or
optional, **P3** exploratory ([REQUIREMENTS](product/REQUIREMENTS.md)).

## Build policy

- Prototypes, experiments and CI builds run on **ephemeral build machines or
  CI runners** with pinned toolchains, never on long-lived shared servers.
- macOS and Windows experiments require real hosts (cloud or physical);
  Linux-only results are never generalized to other platforms.
- Every experiment commits its scripts and raw results so it can be rerun.

## Phases

### Phase 0 — Research and specification

- Research on Tauri, competitors, languages, platforms, automation, licensing.
- Specs in `specs/`, ADRs 0001–0005, repository scaffolding, governance.
- **Acceptance:** specs reviewed; open decisions listed with owners; repo
  passes the public-content check; no code beyond docs tooling.

### Phase 1 — Experiments and core decisions

- Experiments E1–E8 from [LANGUAGE_EVALUATION](core/LANGUAGE_EVALUATION.md#experiments-phase-1):
  bake-off of candidate C (Zig + platform shims) against R (Rust +
  wry/tao, prebuilt), with A (C++) as the size floor. Narrowed on
  2026-12-09 to C, C++, Go and Zig; hardened C++ was selected.
- Pairing channel: TLS 1.3 with pinned keys and mutual authentication
  ([ADR 0006](decisions/0006-pairing-channel.md), accepted 2026-12-10).
- Validate REPORTED platform facts that requirements depend on (iOS install
  from Linux, WebView2 without MSVC, WebKitGTK versions). Done
  2026-12-10 in [TARGET_MATRIX](product/TARGET_MATRIX.md): WebKitGTK
  versions VERIFIED (Linux minimum glibc 2.35); WebView2 static loader
  links with `clang-cl` but was not run; iOS install from Linux documented
  by two tools, not tested on a device.
- CLI prototype (E9): HTTPS download, BLAKE3, Ed25519 and zstd in C++, Go,
  Rust and Zig ([results](../experiments/phase1/e9/RESULTS.md)).
- **Acceptance:** ADR 0004 (runtime language, accepted 2026-12-09: hardened
  C++) and ADR 0005 (CLI language, accepted 2026-12-10: hardened C++)
  accepted with measured tables; pairing ADR
  ([0006](decisions/0006-pairing-channel.md)); module selection ADR
  ([0007](decisions/0007-module-selection.md)); updated
  [TARGET_MATRIX](product/TARGET_MATRIX.md). Done on Linux; Windows, macOS
  and mobile measurements move to the phases that build those targets.

### Phase 2 — Desktop runtime core

- Platform abstraction layer and hosts for macOS, Windows, Linux.
- Windows, custom scheme asset serving, IPC (JSON calls, events, binary
  streams, cancellation, credits) per [IPC](core/IPC.md).
- Fuzzing harnesses for every parser from day one.
- **Acceptance:** `hello` and `stream` reference apps run on 3 desktops;
  IPC benchmarks published; fuzzers running in CI; no listening sockets.
  Done on Linux on 2026-12-10 ([results](../runtime/RESULTS.md),
  [IPC report](../benchmarks/results/2026-12-10-ipc-phase2.md)). The
  Windows PAL is cross-built with clang-cl (MSVC ABI) and mingw-w64 and
  unit-tested under Wine; the
  macOS PAL is written but not compiled. Running the apps on Windows and
  macOS moves to the first phase with those hosts.

### Phase 3 — Operation registry, SDK, security engine

- Operation definition format (ADR), generators for TS SDK, CLI, docs,
  native validators.
- Capability/permission/scope engine with explainable denials.
- `app`, `window`, `event`, `path`, `os` modules.
- **Acceptance:** generated SDK and docs in sync (CI check); property tests
  for permission enforcement; `permissions explain` works.
  Done on 2026-12-10 ([results](../runtime/RESULTS.md#phase-3)): definitions
  in `runtime/ops` ([ADR 0008](decisions/0008-operation-definitions.md)),
  generated tables, [SDK](../sdk/api/README.md) and
  [reference](../docs/reference/README.md) with a drift check and `tsc` in
  CI; the policy engine with property tests; the five core modules; and
  `tureen permissions list|explain`. CLI subcommands generated from
  definitions are for dev operations, which start in Phase 4. The security
  review by a maintainer is still open.

### Phase 4 — Local development loop (MVP slice)

- `tureen` CLI with `--json`/NDJSON, daemon on demand, `create`, `dev`,
  `doctor`, `info`, `logs`.
- Vite integration, live reload levels 1–3 locally.
- Dev bridge: `snapshot`, `act`, `screenshot`; `tureen mcp serve --stdio` with
  the core tool set.
- **Acceptance:** local CSS update < 500 ms p95; an agent completes the
  scripted local task via CLI and via MCP.
  Done on Linux on 2026-12-10 ([results](../runtime/RESULTS.md#phase-4)):
  CSS updates p95 55.8 ms without a dev server and 14.1 ms with Vite
  on the Linux builder under Xvfb; the scripted agent task passes through the
  CLI and through MCP. Each `tureen dev` process is its own session daemon;
  a shared daemon, the `@tureen/vite` plugin and MCP revision 2026-07-28
  are not implemented. The dev loop is POSIX code, built and run on Linux
  only; on Windows it returns `E_UNSUPPORTED`.

### Phase 5 — Packaging, store and distribution

- Global store, GC, budget, lockfile, runtime downloads with signatures.
- `tureen build` producing one format per desktop OS; signing hooks.
- **Acceptance:** criteria in
  [RUNTIME_DISTRIBUTION](core/RUNTIME_DISTRIBUTION.md#acceptance-criteria-phase-5);
  storage benchmark published.
  Done on Linux on 2026-12-10 ([results](../runtime/RESULTS.md#phase-5),
  [storage report](../benchmarks/results/2026-12-10-storage-phase5.md)):
  the BLAKE3 store with signed minisign manifests, `tureen.lock`, GC with a
  budget, HTTPS downloads, offline import, the `.tpak` asset pack
  ([ADR 0009](decisions/0009-runtime-store-and-pack-formats.md)) and
  reproducible `tureen build` with a signing hook. `tureen build` writes
  `tar.gz` on Linux and `.zip` and `.app` layouts for Windows and macOS,
  which have not run on those systems; installers (MSI, DMG, AppImage and
  others), release key rotation and an official release origin are
  **not implemented**.

**MVP = Phases 2–5 on desktop** (see below).

### Phase 6 — Standard modules

- `fs`, `dialog`, `clipboard`, `shell`, `notification`, `menu`, `dragdrop`,
  then P1 optional modules (`tray`, `process`, `http`, `store`, `deeplink`,
  `updater`, `log`).
- Signatures finalized per module ([API_DESIGN](core/API_DESIGN.md#module-catalog)).
- **Acceptance:** each module has tests on all desktop platforms, docs and
  examples; `todo` and `files` reference apps complete.

### Phase 7 — Mobile runtimes and devices

- Android and iOS hosts; dev runtimes for both.
- Discovery, pairing, install, multi-device live reload, build workers
  ([REMOTE_DEVELOPMENT](devloop/REMOTE_DEVELOPMENT.md)).
- **Acceptance:** criteria in
  [REMOTE_DEVELOPMENT](devloop/REMOTE_DEVELOPMENT.md#acceptance-criteria-phase-7);
  LAN live reload < 1 s p95.

### Phase 8 — Agents, testing and inspector

- Full MCP tool set, test runner, evidence bundles, inspector panels P1,
  device locks.
- **Acceptance:** criteria in
  [AGENT_PROTOCOL](agents/AGENT_PROTOCOL.md#acceptance-criteria-phase-8) and
  [TESTING](agents/TESTING.md#acceptance-criteria).

### Phase 9 — Hardening and supply chain

- External security audit; fuzzing campaign; release verification checks on
  every platform; SBOM; provenance attestations; updater with rollback.
- Plugin C ABI v1 frozen.
- **Acceptance:** audit report published with all high findings fixed;
  release pipeline fully automated.

### Phase 10 — 1.0 release candidate

- Migration tooling (Tauri, Electron), remaining package formats, preview
  runtime, documentation site, full benchmark report.
- **Acceptance:** all 1.0 success criteria in
  [PRODUCT](product/PRODUCT.md#success-criteria-for-10) reported (met or
  not met, with data).

## MVP definition

Desktop only (macOS arm64, Windows x64, Linux x64):

- Prebuilt runtime, `standard` profile subset (`app`, `window`, `event`,
  `path`, `os`, `fs`, `dialog`, `clipboard`, `shell`).
- Secure IPC with capabilities and explainable denials.
- `npm create tureen`, `tureen dev` with local live reload, `tureen build`
  (one format per OS), global store with GC.
- CLI JSON, MCP stdio with snapshot/act/logs/screenshot.
- Published benchmarks against Tauri for size, startup, memory, build time
  and storage.

Explicitly not in the MVP: mobile, pairing, workers, inspector UI, preview
runtime, record/replay, visual testing, migration tools.

## Priority overview

| Area | P0 | P1 | P2 | P3 |
|---|---|---|---|---|
| Runtime | Desktop core, IPC, scheme | Mobile, plugins, profiles | Crash hooks | Multi-webview |
| Security | Capabilities, release checks, fuzzing | Audit, updater signing | — | — |
| Build | Store, one format per OS | All formats, SBOM, cross-packaging | Reproducibility extras | — |
| Dev loop | Local live reload | Devices, workers, inspector | Preview, relay | — |
| Agents | CLI JSON, MCP core | Test runner, evidence, locks | Record/replay, visual, checkpoints | — |

## Release engineering

- **Versioning:** SemVer for the CLI, SDK packages and runtime; the runtime
  protocol version is separate and negotiated. Pre-1.0 minor versions may
  break with migration notes.
- **Channels:** `nightly` (main), `beta`, `stable`. Runtime manifests are
  per channel.
- **Release process:** release PR with changelog (generated from
  Conventional Commits and edited by hand), CI builds all targets on
  ephemeral runners, release verification checks
  ([DEVELOPMENT_SECURITY](security/DEVELOPMENT_SECURITY.md#release-verification)),
  signing in an isolated job, publication of runtime manifests, npm packages
  and GitHub release assets.
- **Signing keys:** runtime manifest keys (Ed25519/minisign) held by at least
  two maintainers, offline root key with online subkeys; platform code-signing
  certificates in a managed HSM or CI secret store with restricted access.
- **Supply chain:** pinned CI actions by commit SHA, dependency review, SBOM
  (CycloneDX and SPDX) per artifact, provenance attestations evaluated in
  Phase 9.
- **Security releases:** coordinated per [SECURITY](../SECURITY.md).

## CI/CD strategy

| Stage | Trigger | Runs on | Content |
|---|---|---|---|
| Docs | Every PR | Linux | Markdown lint, link check, public-content check |
| Lint and unit | Every PR (from Phase 2) | Linux | Format, lint, unit tests, generator sync check |
| Platform tests | Every PR touching runtime | macOS, Windows, Linux runners | Integration tests, reference apps |
| Fuzzing | Nightly | Linux | Coverage-guided fuzzers, corpus updates |
| Benchmarks | Weekly and before releases | Dedicated reference machines | Benchmark suite, results as artifacts |
| Release | Tag | All platforms | Build, verify, sign, publish |

Only the docs stage exists in Phase 0.

## Open decisions

| Decision | Phase | Record |
|---|---|---|
| CLI language: hardened C++ (decided) | 1 | [ADR 0005](decisions/0005-cli-language.md) |
| Pairing channel: TLS 1.3 (decided) | 1 | [ADR 0006](decisions/0006-pairing-channel.md) |
| Operation definition format (decided) | 3 | [ADR 0008](decisions/0008-operation-definitions.md) |
| Module selection: profiles (decided) | 1 | [ADR 0007](decisions/0007-module-selection.md) |
| Runtime store, release origin and asset pack formats (decided) | 5 | [ADR 0009](decisions/0009-runtime-store-and-pack-formats.md) |
| Module settings, session grants and runtime profiles (decided) | 6 | [ADR 0010](decisions/0010-module-settings-and-session-grants.md) |
| Native surface presentation (proposed, experimental control plane implemented; macOS S0a failed, Linux/Windows spikes pending, no app frames until producer integration) | post-1.0 | [ADR 0017](decisions/0017-native-surface-presentation.md), [NATIVE_SURFACES](core/NATIVE_SURFACES.md) |
| Preview distribution on iOS | 7 | ADR to be created |
| Trademark search, domain registration, npm scope | 0 | [BRANDING](BRANDING.md) |
| Fiscal host or foundation | Before 1.0 | [GOVERNANCE](../GOVERNANCE.md) |
