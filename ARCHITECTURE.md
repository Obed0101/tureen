# Architecture Overview

This is a one-page summary. The full design is in
[specs/core/ARCHITECTURE.md](specs/core/ARCHITECTURE.md).

**Status:** design only (Phase 0). Runtime language: hardened C++ with C ABI
boundaries ([ADR 0004](specs/decisions/0004-runtime-language.md)).

## Core idea

The app is data; the runtime is a prebuilt host
([ADR 0003](specs/decisions/0003-prebuilt-runtime-host.md)).

```mermaid
flowchart TB
  subgraph App["App package (data)"]
    A1["Frontend assets (Vite output)"]
    A2["tureen.json + tureen.lock"]
    A3["Optional native plugins / sidecars"]
  end
  subgraph RT["Prebuilt runtime (per target + profile, signed)"]
    B["Bridge: IPC, capability checks, dispatch"]
    M["Modules: window, fs, dialog, …"]
    P["Platform layer (C ABI)"]
  end
  W["System WebView<br/>WKWebView · WebView2 · WebKitGTK · Android WebView"]
  App --> RT
  RT --> W
  W <-- "custom scheme + message handlers<br/>(no localhost in production)" --> B
```

## Components

| Component | Shape | Spec |
|---|---|---|
| Runtime (release) | Prebuilt native host per target and module profile | [ARCHITECTURE](specs/core/ARCHITECTURE.md#part-i--production-runtime) |
| Runtime (dev) | Same source plus the dev bridge; never shipped in releases | [DEVELOPMENT_SECURITY](specs/security/DEVELOPMENT_SECURITY.md#release-verification) |
| IPC | JSON calls/events, binary streams, credits, cancellation | [IPC](specs/core/IPC.md) |
| SDK | `@tureen/api`, generated from the operation registry | [API_DESIGN](specs/core/API_DESIGN.md) |
| CLI | One `tureen` binary; daemon on demand; `--json` everywhere | [DEVELOPER_EXPERIENCE](specs/product/DEVELOPER_EXPERIENCE.md#cli) |
| MCP | `tureen mcp serve --stdio`, thin adapter over the dev protocol | [AGENT_PROTOCOL](specs/agents/AGENT_PROTOCOL.md) |
| Store | Global, content-addressed (BLAKE3), signed manifests, GC with budget | [RUNTIME_DISTRIBUTION](specs/core/RUNTIME_DISTRIBUTION.md) |
| Devices and workers | Pairing, install, live reload, remote builds | [REMOTE_DEVELOPMENT](specs/devloop/REMOTE_DEVELOPMENT.md) |
| Inspector | Optional loopback web UI | [INSPECTOR](specs/devloop/INSPECTOR.md) |

## Invariants

1. No listening socket in production builds.
2. Security checks happen in native code using the origin reported by the
   engine; the JS SDK has no security role.
3. Development code is excluded from release runtimes at compile time and
   verified in CI.
4. Optional components cost nothing until used.
5. One operation registry is the source of truth for SDK, CLI, MCP and docs.
