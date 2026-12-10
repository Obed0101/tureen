# 0004. Runtime implementation language

- Status: **Accepted** (2026-12-09): hardened C++ core with C ABI boundaries
- Date: 2026-12-08

## Context

The runtime is small, native and security-critical: it parses untrusted input
from WebViews and controls OS resources. Full analysis:
[LANGUAGE_EVALUATION](../core/LANGUAGE_EVALUATION.md).

## Options considered

| Id | Option | Pre-experiment weighted score (of 500) |
|---|---|---:|
| A0 | C (added 2026-12-09) | — |
| A | C++ | 325 |
| B | Zig only | 285 |
| C | Zig core + thin platform shims (ObjC, C++/COM, Kotlin/JNI, Swift) | 335 |
| D | C++ built with `zig cc` | 325 |
| G | Go core + C platform layer through cgo (added 2026-12-09) | — |
| R | Rust + wry/tao, distributed prebuilt | 410 |

Scores are judgment before measurement, not results.

## Proposed decision

Run a bake-off between **C** and **R** in Phase 1 (experiments E1–E8), with
**A** as a size floor. Zig (C) is selected only if, on all three desktop
platforms, its runtime is **at least 40% smaller** than R with startup time
and idle memory not worse beyond measurement noise, and the fuzzing
experiment (E2) shows no memory-safety findings that R would have prevented
at compile time. Otherwise R is selected.

## Update 2026-12-09: choice narrowed to C, C++, Go and Zig

The maintainers narrowed the choice to **C, C++, Go and Zig**, with no new
platform languages. Rust stays as the reference. Results and the updated
scores (C 360, C++ 380 when hardened, Go 315, Zig 340, Rust 430 of 500) are in
[LANGUAGE_EVALUATION](../core/LANGUAGE_EVALUATION.md#phase-1-results-c-c-go-and-zig-2026-12-09).
Recommendation from the evidence: **C++ core with C ABI boundaries,
built hardened** (standard-library assertions, `_FORTIFY_SOURCE`, stack
protection and trapping undefined-behavior checks; the
[hardening follow-up](../../experiments/phase1/hardening/RESULTS.md)
shows they stop the same test bugs as Zig `ReleaseSafe`, except unsigned
wraparound, at no measured cost). Zig is the alternative; Go is rejected
on size.

## Decision (2026-12-09)

The maintainers accepted the recommendation. The runtime core is written in
**C++ (C++17 or later) with C ABI boundaries**, built hardened in every
configuration, including release.

Reasons, from the Phase 1 evidence:

- Hardened C++ stopped the same test bugs as Zig `ReleaseSafe` except
  unsigned wraparound, at no measured size or speed cost
  ([hardening follow-up](../../experiments/phase1/hardening/RESULTS.md)).
- C++ is a stable, standardized language. Zig is pre-1.0 and breaks code
  between releases; Phase 1 hit one such change (0.17 removed `**`).
- C++ is a native language of the platform APIs: Win32 and COM,
  Objective-C++ for Cocoa and WebKit, and the Android NDK.
- The C++ bridge was about 2× faster than the Zig bridge in every E2 run.

This departs from the thresholds fixed before Phase 1, which compared Zig
with Rust. The maintainers narrowed the choice to C, C++, Go and Zig (see
the update above); Rust is not selected and stays as the reference in
experiments.

Rules that come with the decision:

1. **Hardening flags on by default** for every build: standard-library
   assertions (`_GLIBCXX_ASSERTIONS` or libc++ hardening mode),
   `_FORTIFY_SOURCE`, stack protection, automatic variable initialization,
   trapping checks for signed overflow, bounds and shifts, and full RELRO,
   PIE and non-executable stack where the platform supports them. On
   Windows: `_MSVC_STL_HARDENING`, `/GS`, Control Flow Guard, CET
   compatibility, ASLR and NX.
2. **Bounds-checked copies.** Copies into fixed-size buffers go through
   checked helpers. Windows has no `_FORTIFY_SOURCE`, and no Windows build
   stopped a `memcpy` overflow before it happened.
3. **Checked size arithmetic.** Lengths, offsets and allocation sizes from
   external input use checked helpers (for example
   `__builtin_add_overflow`), because no compiler check covers unsigned
   wraparound with libstdc++.
4. **Fuzzing with AddressSanitizer and UndefinedBehaviorSanitizer in CI**
   for the bridge, IPC and every parser.
5. **A crash handler** that reports where a trap stopped the process,
   because trap-mode checks print no message.
6. **C ABI at module and platform boundaries**, so a module in another
   language remains possible later.

Conditions still open (the decision is revisited if one fails):

- MSVC hardening flags were tested with Microsoft's compiler under Wine,
  not on Windows (**UNVERIFIED** on Windows;
  [results](../../experiments/phase1/hardening/RESULTS.md#windows-msvc-abi-under-wine-2026-12-09)).
  `cl` alone stopped 2 of 7 test bugs before they happened; `clang-cl`
  with the MSVC STL stopped 5 of 7 (6 with the unsigned check). Windows
  release builds therefore use `clang-cl` with the MSVC ABI, unless a run
  on a real Windows host shows a problem.
- macOS with Apple clang and Android are not measured with the hardened
  build (**UNVERIFIED**).

The 24-hour E2 fuzzing run planned in Phase 0 is dropped. It was meant to
compare languages, the choice is made, and the E2 bridges are throwaway
prototypes. Long fuzzing moves to the real runtime: continuous
coverage-guided fuzzing in CI from Phase 2
([IMPLEMENTATION_PLAN](../IMPLEMENTATION_PLAN.md#phase-2--desktop-runtime-core)).

## Consequences

- Memory safety comes from hardening, discipline, review, tooling and
  fuzzing, not from the compiler
  ([SECURITY_MODEL](../security/SECURITY_MODEL.md#memory-safety)).
  Use after free and data races stay a residual risk.
- Build machines need C++ toolchains per platform (clang-cl with the MSVC
  headers and libraries on Windows, Apple clang on macOS, GCC or Clang on Linux, the NDK on Android).
- Trap-mode checks stop the process without a message; a crash handler is
  required.
- App developers are unaffected: they never compile the runtime.
- [ADR 0005](0005-cli-language.md) chose hardened C++ for the CLI too
  (accepted 2026-12-10).

## Evidence

- [E1](../../experiments/phase1/e1/RESULTS.md): size, startup, memory and
  build cost on Linux; size on Windows (build only).
- [E2](../../experiments/phase1/e2/RESULTS.md): bridge fuzzing in Zig,
  Rust, C++ and Go (20 minutes each; the planned 24-hour run was dropped).
- [C++ hardening](../../experiments/phase1/hardening/RESULTS.md): test
  bugs, size, speed and bridge behavior of hardened C++ against Zig
  `ReleaseSafe` (Linux; Windows MSVC, clang-cl and mingw-w64 builds run
  under Wine).
- [E3](../../experiments/phase1/e3/RESULTS.md),
  [E4](../../experiments/phase1/e4/RESULTS.md),
  [E5](../../experiments/phase1/e5/RESULTS.md),
  [E8](../../experiments/phase1/e8/RESULTS.md): Zig and Rust only (E8
  also includes the tuned Zig build on Android).
- macOS: not measured yet.
