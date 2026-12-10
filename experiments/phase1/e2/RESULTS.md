# E2 results — bridge fuzzing (Linux x64)

Status: **short run done on Linux (20 minutes per implementation) for Zig
and Rust, and in a second round for C++ and Go.** The
24-hour run per implementation that
[LANGUAGE_EVALUATION](../../../specs/core/LANGUAGE_EVALUATION.md#experiments-phase-1)
planned was **dropped** when ADR 0004 was accepted: long fuzzing moves to
the real runtime in CI from Phase 2. These are prototype results for the memory-safety
criterion of [ADR 0004](../../../specs/decisions/0004-runtime-language.md).

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13), run
  2026-12-09. Script: [run.sh](run.sh).
- One bridge specification, [SPEC.md](SPEC.md): JSON parser (strict UTF-8,
  depth limit, duplicate keys rejected), request envelope, five operations
  with argument checks, path normalization with a scope check, and a
  compact JSON response writer. It is written twice:
  - candidate C: [zig/bridge.zig](zig/bridge.zig), Zig 0.17.1,
    `ReleaseSafe`, 508 lines;
  - candidate R: [rust/src/lib.rs](rust/src/lib.rs), Rust 1.100.1, safe Rust
    except the C-ABI entry point (one `unsafe` function that turns the
    pointers into slices), 490 lines. Release profile with overflow checks
    and debug assertions on and `panic = "abort"`, so a panic is a crash.
- Both are linked into the same libFuzzer harness, [harness.c](harness.c),
  through one C function. The harness aborts if a response is empty, too
  large or does not start with `{"id":`.
- Instrumentation (clang 19.1.7, libFuzzer, AddressSanitizer):
  - Zig: LLVM bitcode from Zig, compiled by Zig's bundled clang with
    libFuzzer coverage and ASan. Zig's own `-ffuzz` output was rejected by
    libFuzzer ("size of coverage PC tables does not match").
  - Rust: rustc's sanitizer-coverage passes, the same flags cargo-fuzz uses.
    ASan for Rust code needs a nightly compiler, so the Rust code has
    coverage but no ASan. The harness and the allocator are ASan-checked
    for both.
- Fuzzing: 12 hand-written seeds, `-fork=4`, inputs up to 64 KiB,
  1,200 s per implementation, crashes, timeouts and out-of-memory errors
  collected rather than stopping the run.
- Differential check: both uninstrumented builds answer every input of the
  union of both final corpora plus the seeds; responses must be
  byte-identical.

## Results

| | Zig (C) | Rust (R) |
|---|---:|---:|
| Executions in 1,200 s (4 forks) | 360 million | 344 million |
| Final corpus (files) | 1,114 | 1,232 |
| Coverage at the end (libFuzzer `cov`) | 519 | 630 |
| Crashes, timeouts, out-of-memory | **0** | **0** |

Differential check: 2,358 inputs, **0 mismatches**, 0 crashes in either
replay tool. The 12 seed responses were identical before fuzzing started.

Raw data: [results/](results/).

## Reading the numbers

- **No memory-safety findings in either implementation (VERIFIED for this
  run).** The ADR criterion "E2 fuzzing shows no memory-safety findings
  that R would have prevented at compile time" holds so far. A 20-minute
  run is weak evidence: it would catch shallow bugs, not rare ones. The
  planned 24-hour run was dropped (see the status above), so this stays
  weak evidence.
- **Coverage had flattened.** Rust coverage went from 627 to 630 in the last
  five minutes and Zig coverage stayed at 519, so longer runs on the same
  seeds are unlikely to reach much new code. New seeds or a
  structure-aware mutator would add more than time.
- **The coverage numbers are not comparable between languages.** Each one
  counts edges in a different instrumented program: the Zig module also
  instruments the parts of its standard library that it uses, and the two
  compilers split code into edges differently. Only the trend within one
  implementation is meaningful.
- **The two implementations agree byte for byte** on every corpus input,
  so neither has a logic bug that the other lacks on these inputs. Both
  could share the same bug, which a differential check cannot see.
- **The Zig version avoids most of the Zig standard library** (it has its
  own growable buffer and uses the C allocator), because that API changes
  between Zig releases. This is a maintenance cost that the Rust version
  does not have.

## Limits

- 20 minutes per implementation; the planned 24-hour run was dropped.
- Rust code was not ASan-instrumented (stable toolchain). Safe Rust cannot
  produce the memory errors ASan finds, except through `unsafe` code, and
  the only `unsafe` block is the pointer-to-slice conversion at the entry
  point.
- A single fuzzing engine (libFuzzer) and one seed set. No
  structure-aware mutator, no dictionary.
- The bridge is a prototype. It does not include the real IPC transport,
  threads or asynchronous calls; E3 covers cancellation and concurrency.

## Round 2: C++ and Go (2026-12-09)

Added at the maintainers' request, with the same specification, seeds and
time budget. Script: [run_cpp_go.sh](run_cpp_go.sh); raw data:
[results/cpp-go/](results/cpp-go/).

- **C++17**, [cpp/bridge.cpp](cpp/bridge.cpp), 430 lines: a direct port of
  the Rust version with `std::string`, `std::vector` and `std::optional`.
  Fuzzed with libFuzzer, AddressSanitizer and UndefinedBehaviorSanitizer
  (clang 19.1.7, `-fno-sanitize-recover=undefined`) through the same
  [harness.c](harness.c), 4 forks.
- **Go 1.27.5**, [go/bridge.go](go/bridge.go), 585 lines, no `unsafe`;
  [go/capi.go](go/capi.go) (22 lines) exports the C function for the
  replay tool. Fuzzed with Go's own coverage-guided fuzzer (`go test
  -fuzz`, 4 workers) and [go/bridge_test.go](go/bridge_test.go), which
  makes the same checks as the harness. A Go panic (index out of range,
  nil dereference) counts as a crash.
- Differential check: the C++ and Go corpora plus the seeds (1,201
  inputs), answered by all four implementations.

| | C++ | Go |
|---|---:|---:|
| Executions in 1,200 s | 249 million (4 forks) | 228 million (4 workers) |
| Final corpus (files) | 957 | 232 |
| Coverage at the end | libFuzzer `cov` 631 | not reported by `go test` |
| Crashes, sanitizer reports, panics, timeouts | **0** | **0** |

Differential check: 1,201 inputs, **0 mismatches** between Rust and each
of Zig, C++ and Go, and 0 crashes in any replay tool. The 12 seed
responses of all four implementations were identical before fuzzing.
An earlier run of this round (run 1, logs in
[results/cpp-go/run-1/](results/cpp-go/run-1/)) also found 0 crashes; its
differential step failed on a script bug (Go corpus decoding) and was
repeated.

Reading round 2:

- **No findings in C++ or Go in 20 minutes (VERIFIED for this run).** The
  same caveat as above applies: this catches shallow bugs only. The
  C++ port keeps all data in standard containers with value semantics and
  has no manual memory management, so it is the easiest kind of C++ to get
  right; a runtime with callbacks, threads and object lifetimes across
  the WebView boundary is harder, and that is where Bun's use-after-free
  bugs came from
  ([LANGUAGE_EVALUATION](../../../specs/core/LANGUAGE_EVALUATION.md#evidence-summary)).
- **Guarantees differ even when the result is the same.** Go and safe
  Rust rule out out-of-bounds access and use-after-free by construction.
  Zig `ReleaseSafe` checks bounds and overflow at run time but not
  use-after-free. C++ checks nothing by default; standard-library
  hardening modes (`_GLIBCXX_ASSERTIONS`, libc++ hardening) add bounds
  checks to containers but were not used here.
- **Effort:** C++ was the shortest port (430 lines), Go the longest (585,
  mostly from explicit error returns and `gofmt` layout).
- **Engines are not comparable.** libFuzzer and the Go fuzzer count
  executions and coverage differently; Go has no AddressSanitizer
  (it does not need one for code without `unsafe`).

## Earlier runs

- Smoke runs 1 and 2 (30 s each): Zig built with `-ffuzz`. libFuzzer
  rejected its coverage tables, which led to the bitcode build above.
- Smoke run 3 (30 s each): both fuzzers worked; no crashes, no mismatches.
