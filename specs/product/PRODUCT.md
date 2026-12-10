# Product Definition

Status: **Draft** (Phase 0). Nothing described here is implemented. Claims of
superiority are hypotheses to be tested by
[BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md).

## One sentence

Tureen is a framework for building desktop and mobile applications with web
technologies on the operating system's WebView, where **the application is
data and the runtime is a prebuilt, shared, signed host**, and where every
development capability is available to humans and coding agents through the
same versioned protocol.

## The problem

Developers who choose Tauri do so for small binaries, low memory, the system
WebView, a security model with capabilities, and one codebase for desktop and
mobile ([TAURI_COMMUNITY_ANALYSIS](../research/TAURI_COMMUNITY_ANALYSIS.md)).
The costs they report are consistent:

1. **Native compilation for every app.** A Rust toolchain plus platform SDKs,
   cold builds measured in minutes, and per-project `target/` directories of
   several gigabytes.
2. **Development storage.** Each project re-compiles mostly the same native
   code; caches are per project and grow without a budget.
3. **WebView differences** across engines and OS versions, discovered late.
4. **Mobile and remote development friction.** Device setup, reinstall loops,
   no uniform way to see and drive a running app on several devices.
5. **Weak automation for agents.** Testing and inspection depend on
   per-platform tools; macOS lacks a WKWebView WebDriver.

Most conventional apps never change the native layer; they use windows,
files, dialogs, notifications, menus and a few more modules. Compiling a
native binary per app is therefore avoidable for them.

## Target users

| Persona | Need | What Tureen offers |
|---|---|---|
| Web developer shipping a desktop app | No Rust/C++ toolchain, small output, fast builds | `npm create tureen`, Vite, prebuilt runtime, build = package |
| Team with desktop + mobile targets | One frontend, live updates on real devices | Paired devices, multi-device live reload, preview runtime |
| Coding agent working on an app | Reliable, structured control of the dev loop | CLI with JSON, built-in MCP, accessibility snapshots with refs, evidence |
| Developer migrating from Tauri or Electron | Keep the app, lose the build cost | Compatibility package and `tureen migrate` report |
| Security-minded maintainer | Least privilege, auditable releases | Capabilities, explainable denials, signed runtimes, SBOM, no listeners |

Non-target (at least before 1.0): apps that need a pinned browser engine,
games needing native GPU pipelines, apps whose core value is heavy custom
native code.

## Product pillars

1. **No native toolchain for conventional apps.** Build means bundling the
   frontend with Vite and packaging it with a prebuilt runtime downloaded once
   into a global, content-addressed store.
2. **Small and fast at runtime.** System WebView, minimal host, measured
   against Tauri on identical apps.
3. **Secure by default.** No listening socket in production, origin-bound
   capabilities, scoped permissions, signed artifacts, release builds proven
   free of development code ([SECURITY_MODEL](../security/SECURITY_MODEL.md)).
4. **One development loop on every device.** Pair once, install a dev build
   once, then every change reaches every device at the cheapest update level
   ([LIVE_RELOAD](../devloop/LIVE_RELOAD.md)).
5. **Built for agents.** Every capability is an operation in a registry that
   generates the TypeScript SDK, CLI, MCP tools and docs
   ([AGENT_PROTOCOL](../agents/AGENT_PROTOCOL.md)).
6. **Light by default, powerful on demand.** Inspector, preview runtime,
   workers and recording are optional components that cost nothing until used
   ([ARCHITECTURE](../core/ARCHITECTURE.md#components-and-their-shape)).

## What Tureen keeps from Tauri

System WebView, small binaries, capability-based security, a typed JS API,
official plugins for common needs, desktop + mobile, bundlers and updater.
See [FEATURE_PARITY](FEATURE_PARITY.md).

## What Tureen does differently

| Area | Tauri v2 | Tureen (proposed) |
|---|---|---|
| App backend | Rust crate compiled per app | Prebuilt runtime; app logic in TS; native plugins optional |
| Build | `cargo build` + bundle | Vite build + package; no compiler for conventional apps |
| Dev storage | Per-project `target/` | Global store with GC and a size budget |
| Permission errors | Denied | Denied with an explanation of the missing grant (dev) |
| Device development | Per-platform CLI flows | Pairing, multi-device live reload, preview runtime |
| Automation | WebDriver (no macOS), community MCP | Built-in dev bridge, CLI JSON, MCP, snapshots, evidence |

## What Tureen will not be

- A browser engine distribution. Engine differences are handled with
  detection, compatibility reports and testing, not by shipping Chromium.
- A general remote-administration tool. Development features act only inside
  the authorized app and project.
- A cloud service. Everything works locally; remote workers and relays are
  self-hosted options.

## Success criteria for 1.0

Each criterion must be demonstrated by published, reproducible benchmarks:

1. A reference app builds on a clean machine without a native compiler on
   macOS, Windows and Linux.
2. Packaged app size and idle memory are within 10% of, or better than, a
   functionally identical Tauri app on every desktop platform.
3. Development storage for 10 projects is at least 5× smaller than the
   equivalent Tauri setup, including an optimized Tauri configuration.
4. CSS change visible on a paired phone in under 1 s (p95).
5. An agent can create, run, inspect, test and fix an app using only the CLI
   or MCP, with evidence collected automatically.
6. External security audit completed and published.

If a criterion is not met, it is reported as not met.
