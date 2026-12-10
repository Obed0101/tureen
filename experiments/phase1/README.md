# Phase 1 Experiments

Status: **Linux complete** (2026-12-10). Linux runs are recorded per
experiment in the table below; macOS, Windows and device runs need real
hosts and move to the phases that build those targets. These experiments
decided [ADR 0004](../../specs/decisions/0004-runtime-language.md)
(runtime language: hardened C++, accepted 2026-12-09),
[ADR 0005](../../specs/decisions/0005-cli-language.md) (CLI language:
hardened C++, accepted 2026-12-10) and
[ADR 0007](../../specs/decisions/0007-module-selection.md) (module
selection),
following
[LANGUAGE_EVALUATION](../../specs/core/LANGUAGE_EVALUATION.md#experiments-phase-1)
and [BENCHMARK_METHODOLOGY](../../specs/BENCHMARK_METHODOLOGY.md).

Code here is **throwaway prototype code**. It is not the Tureen runtime and
must not be copied into it without review.

## Rules

- Run only on disposable build machines or CI runners, never on long-lived
  shared servers or developer laptops.
- Every run records machine, OS, toolchain and library versions next to its
  results.
- Linux results are never generalized to macOS, Windows, Android or iOS.
- Decision thresholds are fixed **before** running (below) and are not
  changed after seeing results.

## Candidates

| Id | Candidate | Linux prototype |
|---|---|---|
| A | C on the platform C APIs (size floor) | `e1/c/` |
| A′ | C++ on the platform C APIs (added in round 2) | `e1/cpp/` |
| G | Go core + C platform layer through cgo (added in round 2) | `e1/go/` |
| C | Zig core + thin platform shims | `e1/zig/` |
| R | Rust + wry/tao | `e1/rust/` |

C++ and Go were added on 2026-12-09 at the maintainers' request, to decide
between C, C++, Go and Zig. Rust stays as the reference.

## Experiment plan

| Id | Experiment | Hosts | Depends on | Status |
|---|---|---|---|---|
| E1 | Hello window + custom scheme + IPC round trip; size, build cost, startup, memory | Linux now; macOS and Windows on real hosts | — | **Linux done** for C, C++, Go, Zig and Rust ([results](e1/RESULTS.md)): C, C++ and tuned Zig 4 KiB xz, Rust 245, Go 570; Zig `ReleaseSafe` size and TLS fixed with a small panic handler; Windows build-only done; Windows runtime and macOS pending |
| E7 | Asset pack compression (zstd vs brotli vs none) on real Vite outputs | Linux | — | **Linux done**: zstd-19 per file recommended ([results](e7/RESULTS.md)); WebView2/WKWebView encoding check pending |
| E6 | Serialization: JSON vs CBOR vs raw, including JS decoder size | Linux | — | **Linux done**: script messages cannot carry binary on WebKitGTK; custom-scheme fetch bodies can ([results](e6/RESULTS.md)) |
| E2 | Bridge parser + dispatch in Zig, Rust, C++ and Go; coverage-guided fuzzing with sanitizers through a shared C-ABI libFuzzer harness (Go: `go test -fuzz`) | Linux | E1 | **Short run done** (20 min each, four languages): 0 crashes, 0 differential mismatches ([results](e2/RESULTS.md)); 24 h run dropped (long fuzzing moves to CI in Phase 2) |
| E4 | Module selection: profiles vs link kit vs loadable modules | Linux, then others | E1 | **Linux done** for Zig, Rust and C++: profiles smallest; C++ profiles 8/12/514 KiB xz, link kit within 1 KiB, loadable modules 0.7–1.1 ms init ([results](e4/RESULTS.md)); decided [ADR 0007](../../specs/decisions/0007-module-selection.md) |
| E5 | Binary channel per platform | Linux (WebKitGTK scheme bodies) first; Windows (SharedBuffer); Android (web messages) | E1 | **Linux done**: scheme fetch is the binary channel; no engine backpressure, no streaming upload ([results](e5/RESULTS.md)); Windows and Android pending |
| E3 | Cancellation during window close, 10k in-flight calls, backpressure; leak checks | Linux first | E1, E5 | **Linux done**: cancellation and credit-based streams work; no host leaks ([results](e3/RESULTS.md)) |
| E8 | Android (Kotlin + JNI) and iOS (Swift/ObjC) host skeletons | Android on Linux; iOS needs macOS | E1 | **Android built, not run** (no KVM): same Kotlin host for both cores; Zig `ReleaseSafe` 30–35% smaller than Rust; tuned Zig (safety checks on) 4 KiB xz, no TLS block, APK 80 vs 619 KiB ([results](e8/RESULTS.md)); Android run and iOS pending |
| E1/E2 follow-up | C++ hardening: standard-library assertions, fortify, stack protection, trapping undefined-behavior checks; compared with Zig `ReleaseSafe` | Linux; Windows under Wine | E1, E2 | **Linux done; Windows under Wine** ([results](hardening/RESULTS.md)): hardened C++ stops 6 of 7 test bugs (GCC) or 7 of 7 (Clang + libc++), like Zig; unsigned wraparound is the gap; +0.6 KiB xz, no measured speed cost. MSVC ABI: `cl` stops 2 of 7, `clang-cl` 5 of 7 (6 with the unsigned check); no `memcpy` check before the overflow. WebView2 static loader links with `clang-cl` (+17 KiB xz), not run. Real Windows host and macOS pending |
| E9 | CLI prototype: HTTPS with a private CA, BLAKE3, Ed25519, zstd; size, startup, fetch time, memory, dependencies | Linux | — | **Linux done** for C++, Go, Rust and Zig ([results](e9/RESULTS.md)): all reject bad signatures and untrusted servers; static C++ 2 MiB xz and fastest fetch, Zig 355 KiB but 3.7× slower fetch; decided [ADR 0005](../../specs/decisions/0005-cli-language.md) |

E2–E8 extend the E1 prototypes, so their scripts are written once E1 shows
that all three prototypes build and run.

## E1 protocol (Linux)

1. `./run.sh probe` records the machine (OS, CPUs, memory, disk, sudo,
   WebKitGTK availability). Nothing is installed.
2. `./run.sh all`:
   - installs WebKitGTK 4.1 development packages and Xvfb from the
     distribution (size of system dependencies recorded),
   - installs Rust (minimal profile) and Zig in isolated directories inside
     the job directory, recording install time and size; the Zig tarball is
     checked against the official release index checksum,
   - builds A (`-Os`), C (`ReleaseSafe` and `ReleaseSmall`) and R
     (size-optimized release profile: LTO, `opt-level = "s"`,
     `codegen-units = 1`, `panic = "abort"`, `strip`) from clean state;
     Rust crate download is timed separately from compilation,
   - measures each binary under Xvfb: 30 startup runs after 3 warm-ups
     (spawn → two animation frames after load), 5 memory samples (PSS of the
     process tree including WebKit helper processes, 10 s after ready),
     5 × 1000 sequential IPC round trips,
   - writes `results/*.json` and `results/SUMMARY.md`.

All three prototypes serve the same page from a `tureen://` custom scheme with
no listening socket. A and C use WebKitGTK's script message handler with
reply; R uses wry's IPC handler and `evaluate_script` for the reply, which is
what wry offers.

### Known limits of E1 on Linux

- A virtual display (Xvfb) has no GPU; absolute startup numbers are not
  representative of desktops. Comparisons between candidates on the same
  machine are the result that matters.
- A 4 vCPU / 8 GB builder makes Rust clean builds slower than on a laptop;
  build times are reported with the machine description.
- WebKitGTK dominates memory for all candidates; differences in the host
  binary are expected to be small relative to the WebView.

## Decision thresholds (fixed before running)

From [ADR 0004](../../specs/decisions/0004-runtime-language.md):

- C (Zig) is selected only if, on **all three desktop platforms**, its
  runtime is **≥ 40 % smaller** (compressed) than R, startup and idle memory
  are not worse beyond noise (95 % CI of the difference includes zero or
  favors C), and E2 fuzzing shows no memory-safety findings that R would have
  prevented at compile time.
- Otherwise R is selected.
- Linux E1 alone cannot decide; it decides whether to continue C past E1
  (continue if C is ≥ 40 % smaller than R on Linux).

## Hosts still needed

| Need | For | Status |
|---|---|---|
| Linux x64 disposable builder | E1–E7 Linux | Available |
| macOS (Apple silicon) | E1 macOS, E5, E8 iOS | **Not available** |
| Windows x64 | E1 Windows runtime metrics and MSVC builds, E5 | **Not available** (the Linux builder has no KVM, so no VM) |
| Android device or emulator with KVM | E8 run, E5 Android | **Not available** (the Linux builder has no KVM) |
