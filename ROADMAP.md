# Roadmap

Tureen has no release dates yet; they will be set after Phase 1 produces
measurements. Detailed acceptance contracts:
[IMPLEMENTATION_PLAN](specs/IMPLEMENTATION_PLAN.md).

| Phase | Goal | Status |
|---|---|---|
| 0 | Research, specifications, repository | **Done** |
| 1 | Experiments: runtime language bake-off, IPC transports, pairing channel | **Done on Linux** ([experiments](experiments/phase1/README.md)); other hosts move to later phases |
| 2 | Desktop runtime core (macOS, Windows, Linux) | **Done on Linux** ([results](runtime/RESULTS.md)); Windows cross-built (clang-cl, mingw) and unit-tested under Wine; Windows and macOS apps need hosts |
| 3 | Operation registry, SDK, security engine | **Done** ([results](runtime/RESULTS.md#phase-3)); security review by a maintainer open |
| 4 | Local dev loop: CLI, live reload, dev bridge, MCP | **Done on Linux** ([results](runtime/RESULTS.md#phase-4)); Windows returns `E_UNSUPPORTED`, macOS not built |
| 5 | Packaging, global store, runtime distribution | **Done on Linux** ([results](runtime/RESULTS.md#phase-5)); Windows and macOS archives are produced but not run, the store is POSIX-only; security review by a maintainer open |
| — | **MVP (desktop)** = Phases 2–5 | — |
| 6 | Standard modules | **Done on Linux** ([results](runtime/RESULTS.md#phase-6)); Windows and macOS return `E_UNSUPPORTED` for desktop services |
| 7 | Android and iOS runtimes; devices, pairing, workers | **Implemented; acceptance open** ([results](runtime/RESULTS.md#phase-7)): Linux pairing, previews, workers and listener checks verified; Android builds and host tests pass; phone, Wi-Fi, USB and Mac gates need hardware |
| 8 | Agents, testing, inspector | **Done on Linux** ([results](runtime/RESULTS.md#phase-8)); macOS and Windows test runs need hosts |
| 9 | Hardening, external audit, supply chain | **Implemented on Linux; acceptance open** ([results](runtime/RESULTS.md#phase-9)): external audit and a signed, published release are not done |
| 10 | 1.0 release candidate: migration tools, preview runtime, full benchmarks | **Implemented on Linux; criteria reported** ([results](runtime/RESULTS.md#phase-10)): 2 of 6 success criteria met on Linux, none on every platform |

How to influence the roadmap: open an RFC issue or comment on the relevant
spec ([CONTRIBUTING](CONTRIBUTING.md)).
