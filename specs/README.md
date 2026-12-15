# Tureen Specifications

All specifications are **drafts** from Phase 0 unless marked otherwise.
Nothing described here is implemented yet. Claims about performance or
security are hypotheses until a linked benchmark or audit says otherwise.

Evidence vocabulary used throughout: **VERIFIED**, **REPORTED**,
**UNVERIFIED**; gap types **impossible**, **hard**, **not implemented**,
**no evidence** ([RESEARCH_SOURCES](research/RESEARCH_SOURCES.md)).

## Start here

1. [PRODUCT](product/PRODUCT.md) — what Tureen is and is not.
2. [ARCHITECTURE](core/ARCHITECTURE.md) — the whole system.
3. [IMPLEMENTATION_PLAN](IMPLEMENTATION_PLAN.md) — phases, MVP, release engineering.

## Index

| Area | Document | Covers |
|---|---|---|
| Product | [PRODUCT](product/PRODUCT.md) | Problem, users, pillars, 1.0 success criteria |
| | [REQUIREMENTS](product/REQUIREMENTS.md) | Prioritized, verifiable requirements |
| | [FEATURE_PARITY](product/FEATURE_PARITY.md) | Tauri v2 parity matrix and migration |
| | [DEVELOPER_EXPERIENCE](product/DEVELOPER_EXPERIENCE.md) | First run, daily loop, **CLI spec**, exit codes, CLI distribution |
| | [TARGET_MATRIX](product/TARGET_MATRIX.md) | Targets, triples, host capabilities, WebKitGTK matrix |
| Core | [ARCHITECTURE](core/ARCHITECTURE.md) | Layers, processes, packages, PAL, dev ecosystem shape |
| | [IPC](core/IPC.md) | Message model, transports per platform, limits |
| | [API_DESIGN](core/API_DESIGN.md) | Operation registry, naming, errors, module catalog, config |
| | [RUNTIME_DISTRIBUTION](core/RUNTIME_DISTRIBUTION.md) | Store, GC, verification, packaging, SBOM |
| | [PLUGIN_SYSTEM](core/PLUGIN_SYSTEM.md) | JS, native (C ABI) and sidecar plugins |
| | [NATIVE_SURFACES](core/NATIVE_SURFACES.md) | Native surface presentation: feasibility, platform matrix, API, data plane and experimental first-slice implementation status (proposed ADR) |
| | [LANGUAGE_EVALUATION](core/LANGUAGE_EVALUATION.md) | Runtime language choice (hardened C++), Phase 1 results |
| Security | [SECURITY_MODEL](security/SECURITY_MODEL.md) | Runtime threat model, capabilities, memory safety |
| | [DEVELOPMENT_SECURITY](security/DEVELOPMENT_SECURITY.md) | Roles, pairing crypto, exposure, release verification |
| Dev loop | [LIVE_RELOAD](devloop/LIVE_RELOAD.md) | Update levels, tunnel, preview runtime |
| | [REMOTE_DEVELOPMENT](devloop/REMOTE_DEVELOPMENT.md) | Discovery, pairing, installation, build workers, Internet |
| | [INSPECTOR](devloop/INSPECTOR.md) | Panels, data flow, native DevTools |
| Agents | [AGENT_PROTOCOL](agents/AGENT_PROTOCOL.md) | Entities, snapshots, MCP 2026-07-28, CLI for agents, locks |
| | [TESTING](agents/TESTING.md) | Test API, drivers, evidence, record/replay, visual, checkpoints |
| Cross-cutting | [BENCHMARK_METHODOLOGY](BENCHMARK_METHODOLOGY.md) | Runtime, IPC, build, storage, dev-loop and agent benchmarks |
| | [BRANDING](BRANDING.md) | Name, availability, palette, logo, trademark policy |
| | [IMPLEMENTATION_PLAN](IMPLEMENTATION_PLAN.md) | Phases 0–10, MVP, CI/CD, release engineering |
| Research | [TAURI_COMMUNITY_ANALYSIS](research/TAURI_COMMUNITY_ANALYSIS.md) | Why people choose Tauri and what hurts |
| | [COMPETITIVE_ANALYSIS](research/COMPETITIVE_ANALYSIS.md) | Competitors, storage evidence, reuse vs build |
| | [AUTOMATION_LANDSCAPE](research/AUTOMATION_LANDSCAPE.md) | MCP, automation tools, inspection, platform constraints |
| | [LICENSING](research/LICENSING.md) | Dependency licenses and reuse constraints |
| | [RESEARCH_SOURCES](research/RESEARCH_SOURCES.md) | All cited sources |
| Decisions | [decisions/](decisions/) | ADRs 0001–0017 |

## Requested topics and where they live

Some topics were consolidated to avoid duplication:

| Topic | Location |
|---|---|
| CLI_SPEC | [DEVELOPER_EXPERIENCE § CLI](product/DEVELOPER_EXPERIENCE.md#cli) |
| DEVICE_DISCOVERY, DEVICE_PAIRING | [REMOTE_DEVELOPMENT](devloop/REMOTE_DEVELOPMENT.md) + [DEVELOPMENT_SECURITY](security/DEVELOPMENT_SECURITY.md#identities-and-pairing) |
| REMOTE_BUILD_WORKERS | [REMOTE_DEVELOPMENT § Build workers](devloop/REMOTE_DEVELOPMENT.md#build-workers) |
| PREVIEW_RUNTIME | [LIVE_RELOAD § Preview runtime](devloop/LIVE_RELOAD.md#preview-runtime-install-once-open-many-projects) |
| MCP_SPEC | [AGENT_PROTOCOL § MCP server](agents/AGENT_PROTOCOL.md#mcp-server) |
| AUTOMATION, VISUAL_TESTING | [TESTING](agents/TESTING.md) |
| ECOSYSTEM_ARCHITECTURE | [ARCHITECTURE Part II](core/ARCHITECTURE.md#part-ii--development-ecosystem) |
| EXTENDED_BENCHMARKS | [BENCHMARK_METHODOLOGY](BENCHMARK_METHODOLOGY.md#development-loop-extended) |
| SECURITY (development) | [DEVELOPMENT_SECURITY](security/DEVELOPMENT_SECURITY.md) |
