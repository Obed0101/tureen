# E1 results

Status: **Linux done (round 2 adds C++, Go and a tuned Zig build); Windows
build-only done (no runtime metrics); macOS pending.** These
are prototype numbers for the decision rule in
[ADR 0004](../../../specs/decisions/0004-runtime-language.md). They are not a
Tureen benchmark and must not be quoted as one: no competitor framework was
measured, and the workload is a hello-world page.

## Linux x64

### Setup

- Disposable x64 builder: 4 vCPU, 8 GB RAM, Debian 13, kernel 6.18,
  headless X server (Xvfb). Raw probe: [results/linux/probe.txt](results/linux/probe.txt).
- WebKitGTK 2.54.3 (`webkit2gtk-4.1`), GCC 14.2, Zig 0.17.1, Rust 1.100.1
  with wry 0.53.5 and tao 0.34.8.
- Prototypes: [c/main.c](c/main.c) (A), [zig/src/main.zig](zig/src/main.zig)
  (C), [rust/src/main.rs](rust/src/main.rs) (R). All three serve the same
  [web/index.html](web/index.html) over a custom scheme and answer the same
  IPC messages. Script: [run.sh](run.sh), harness: [measure.py](measure.py).
- Startup: 3 warm-ups, then 30 runs; process spawn → `ready` message sent
  after two animation frames. Memory: PSS of the whole process tree
  (including WebKit helper processes) 10 s after `ready`, 5 runs. IPC: 1,000
  sequential round trips in batches of 20, 5 runs.

### Results (run 4, 2026-12-09)

| Impl | Binary KiB | xz KiB | Clean build s | Startup median ms (p95) | PSS median MB | IPC mean µs |
|---|---:|---:|---:|---:|---:|---:|
| A — C | 14 | 4 | 0.49 | 241.6 (250.9) | 263.2 | 68 |
| C — Zig ReleaseSafe | 254 | 76 | 5.68 | 232.5 (238.3) | 269.9 | 51 |
| C — Zig ReleaseSmall | 10 | 4 | n/a | 224.0 (231.5) | 263.0 | 51 |
| R — Rust + wry/tao | 669 | 244 | 48.06 (+1.98 fetch) | 235.8 (252.2) | 263.6 | 66 |

Raw data: [results/linux/](results/linux/). Build cost beyond time:

| Item | Size |
|---|---:|
| Rust toolchain (minimal profile) | 620 MiB |
| Zig toolchain (extracted) | 357 MiB |
| System packages (WebKitGTK dev, Xvfb) | 660 MiB |
| Rust target dir after one release build | 468 MiB, 279 crates |

### Reading the numbers

- **Size (VERIFIED for this app).** Zig ReleaseSafe is 69% smaller than
  Rust after xz (76 vs 244 KiB). This passes the ≥40% threshold, so
  **candidate C continues past E1**. The ratio is inflated by a hello world:
  Rust's overhead (std, wry/tao abstractions) is mostly fixed, so the gap
  shrinks as the runtime grows. E4 must re-check it with real modules.
- **Startup and memory (VERIFIED: no meaningful difference).** WebKit
  dominates both. Between runs on different builders, startup medians moved
  by about 45 ms for every implementation (run 3: 183–190 ms; run 4:
  224–242 ms), which is larger than any gap between implementations. The
  ordering also changed between runs. Startup differences of this size are
  not resolvable with this setup.
- **Zig ReleaseSafe uses about 7 MB more PSS** in both runs 3 and 4, and
  the cause is found (VERIFIED, follow-up below): a 256 KiB thread-local
  block that every thread of the UI process carries. ReleaseSmall does not
  have it.
- **IPC (weak evidence).** `performance.now()` is coarsened to about 1 ms in
  this engine, so per-call percentiles are quantized (every batch reads as
  50, 100, 150 or 200 µs per call). Only the mean over 1,000 calls is
  usable. C and Zig run the same WebKit API calls yet differ by 17 µs, so
  the spread between implementations is within noise at n = 5. E3
  measures IPC with a native clock.
- **Build cost (VERIFIED).** Clean build: C 0.5 s, Zig 5.7 s, Rust 48 s on
  4 vCPU. For Tureen users this matters only for native plugins, because
  the runtime ships prebuilt.

### Follow-up: where the extra Zig ReleaseSafe memory goes

Script: [pss.sh](pss.sh) with [pss_breakdown.py](pss_breakdown.py). It
records PSS per process and per mapping of the UI process 10 s after
`ready`, 3 runs, same builder class, 2026-12-09.

| Impl | UI process MB | WebKit web process MB | Network process MB | UI anonymous memory MB | 29 thread stacks, KiB in memory |
|---|---:|---:|---:|---:|---:|
| A — C | 83.5 | 155.5 | 23.9 | 4.0 | 344 |
| C — Zig ReleaseSafe | 90.3 | 155.8 | 24.1 | 11.5 | 7,768 |
| C — Zig ReleaseSmall | 83.7 | 155.6 | 24.0 | 4.0 | 344 |

- The whole difference is in the UI process, in the stacks of its 29
  threads (WebKit and GLib threads, not Zig code). Each one has about
  268 KiB in memory instead of 12 KiB.
- The ReleaseSafe binary has a thread-local storage segment of 262,165
  bytes (`TLS`, no file content, so all zero-initialized). ReleaseSmall and
  C have none ([results/linux/pss-segments.txt](results/linux/pss-segments.txt)).
  glibc places the thread-local block of every thread at the top of its
  stack and clears it, so the cost is 256 KiB per thread: 29 × 256 KiB
  = 7.3 MiB, the difference measured.
- **The 256 KiB is the per-thread alternate signal stack of the Zig
  standard library (VERIFIED).** The LLVM IR of the build has one large
  thread-local global, `Thread.maybeAttachSignalStack.global.signal_stack`,
  a `[262144 x i8]` array. Its size is `std.Options.signal_stack_size`,
  default `1 << 18`. The segfault handler uses it to print stack traces
  after a stack overflow
  ([tls/results/diag.txt](tls/results/diag.txt)). Thread-local symbols do
  not appear in the symbol table of the stripped build
  ([results/linux/pss-zig-safe-symbols.txt](results/linux/pss-zig-safe-symbols.txt)),
  which is why the first search missed it.
- The cost grows with the thread count of the process, not with the app.
  **Fix: set `signal_stack_size = null`** (round 2 below). The TLS segment
  drops to 21 bytes and the extra PSS disappears.
- **The E4 Zig binaries have the same block (VERIFIED).** The `minimal` and
  `standard` profiles built with ReleaseSafe have a TLS segment of memsz
  0x40018 (256 KiB); the same profiles built with ReleaseSmall have no TLS
  segment ([../e4/results/tls-check.txt](../e4/results/tls-check.txt),
  script [../e4/tls_check.sh](../e4/tls_check.sh)). The block is in the
  standard library, not in the app code. It does not change file sizes
  (file size of the segment is 0).

### Limits

- One builder class, headless X, no GPU; not a reference machine under
  [BENCHMARK_METHODOLOGY](../../../specs/BENCHMARK_METHODOLOGY.md).
- Sample sizes for memory and IPC (n = 5) are below the methodology minimum;
  acceptable for a go/no-go filter, not for published claims.
- Linux results are not generalized to Windows or macOS.

### Earlier runs

- Run 1: build failed (disk full on a small in-memory job directory).
- Run 2: Rust binary missing (shared cargo target directory on the builder).
- Run 3: valid size, startup and memory; IPC unusable (timer clamping).
- Run 4: the main Linux report above.
- Run 5: round 2 (C++, Go, tuned Zig, and the other four again).

### Round 2: C++, Go and a tuned Zig build (run 5, 2026-12-09)

Added at the maintainers' request, to compare C, C++, Go and Zig directly.
Same builder class, same page, same harness and run counts; all seven
binaries were built and measured in one job
([results/linux-compare/](results/linux-compare/), probe in
[probe.txt](results/linux-compare/probe.txt)).

New prototypes:

- **A′ — C++17**, [cpp/main.cpp](cpp/main.cpp): calls the WebKitGTK C API
  directly (no C++ wrapper library), uses `std::string`, `string_view`,
  `chrono` and lambdas, built with `-Os -s -fno-exceptions -fno-rtti`.
  `libstdc++` is linked dynamically, as usual on Linux.
- **G — Go 1.27.5**, [go/main.go](go/main.go): Go core over a small C
  platform layer through cgo, [go/pal_linux.c](go/pal_linux.c), which
  implements the same C interface as the Windows shim
  ([win/tureen_pal.h](win/tureen_pal.h)). Go cannot pass a Go function to
  C as a callback without such a layer. Built with
  `-trimpath -ldflags="-s -w"`.
- **C, tuned — Zig `ReleaseSafe`** with two root declarations from
  [zig/src/tuned.zig](zig/src/tuned.zig): a panic handler that prints the
  message and aborts, and `signal_stack_size = null`. Safety checks stay
  on (overflow, bounds, null unwrap).

| Impl | Binary KiB | xz KiB | Clean build s | Startup median ms (p95) | PSS median MB | IPC mean µs | Lines |
|---|---:|---:|---:|---:|---:|---:|---:|
| A — C | 14 | **3.8** | 0.65 | 228.8 (238.2) | 263.2 | 64 | 49 |
| A′ — C++ | 18 | **4.5** | 0.97 | 234.9 (248.1) | 262.0 | 52 | 60 |
| G — Go + cgo | 1,525 | **570** | 4.05 | 231.3 (241.9) | 264.2 | 74 | 88 |
| C — Zig `ReleaseSafe` (default) | 255 | 76 | 5.58 | 235.9 (244.1) | 269.9 | 52 | 99 |
| C — Zig `ReleaseSafe`, tuned | 11 | **3.8** | 2.98 | 230.5 (241.5) | 263.0 | 51 | 99 + 13 |
| C — Zig `ReleaseSmall` | 11 | 3.6 | n/a | 242.7 (252.3) | 263.0 | 66 | 99 |
| R — Rust + wry/tao | 669 | 245 | 49.86 | 234.0 (241.5) | 263.7 | 67 | 79 |

Lines are non-blank, non-comment lines of the prototype source (Go: Go
file plus its C layer). Toolchains installed in the job: Rust 620 MiB,
Zig 357 MiB, Go 233 MiB; C and C++ use the distribution GCC 14.2.

Zig variants that keep `ReleaseSafe` (each builds the E1 app and a
one-line integer-overflow test; [tls/diag.sh](tls/diag.sh),
[tls/results/variants.txt](tls/results/variants.txt)):

| Variant | xz KiB | TLS segment | Overflow test |
|---|---:|---|---|
| default | 76.2 | 256 KiB | panic message, abort |
| `signal_stack_size = null` | 75.9 | 21 bytes | panic message, abort |
| `std.debug.simple_panic` | 71.1 | 256 KiB | message, then trap |
| panic handler that only traps | 3.8 | none | trap, no message |
| tuned (print message, abort; no signal stack) | 3.8 | none | `panic: integer overflow`, abort |

Reading round 2:

- **The Zig `ReleaseSafe` size and memory problems are fixed (VERIFIED on
  Linux).** About 72 of the 76 KiB come from the default panic handler
  (message formatting, stack-trace and debug-info code), not from the
  safety checks. With a short panic handler, `ReleaseSafe` is the size of
  C (3.8 KiB xz) and its PSS matches C (263.0 MB). The checks still fire:
  the overflow test prints the message and aborts. The cost is no stack
  trace on panic; a runtime can log the panic message and a crash dump
  instead.
- **C, C++ and tuned Zig are equal on Linux.** All three are 4–5 KiB
  compressed; startup and memory differences are inside the noise
  described above.
- **Go is the largest candidate: 570 KiB xz, 2.3× Rust and about 150×
  C (VERIFIED).** The Go runtime (garbage collector, scheduler) is
  linked into every binary. Startup, memory and IPC are not worse within
  noise, because WebKit dominates. Go fails the size goal of
  [ADR 0004](../../../specs/decisions/0004-runtime-language.md) and is
  larger than the Rust reference.
- The measured tuned binary predates a one-line fix (flush the message
  before `abort`). The rebuilt binary has the same size (11,528 bytes);
  its xz size differs by 4 bytes.

## Windows x64 (cross-compiled, build only)

### Setup

- Cross-compiled on the same Linux builder class with [win/build.sh](win/build.sh).
  The builder has no hardware virtualization (no KVM), so no Windows VM was
  possible. **Startup, memory and IPC were not measured, and the binaries
  were not run.** They need a real Windows host.
- All three use the GNU ABI (`x86_64-w64-mingw32`): mingw-w64 GCC 14 for A,
  Zig 0.17.1 for C, Rust 1.100.1 `x86_64-pc-windows-gnu` for R (wry 0.53.5,
  tao 0.34.8, webview2-com 0.38.2). The P0 target is the MSVC ABI
  ([TARGET_MATRIX](../../../specs/product/TARGET_MATRIX.md#target-names));
  MSVC builds need a Windows host or the MSVC SDK and are still pending.
- A and C share a C shim, [win/pal_win.c](win/pal_win.c), over the WebView2
  C COM interface from the `Microsoft.Web.WebView2` NuGet SDK 1.0.4370.26
  (header only at build time). Assets are served through
  `WebResourceRequested` on `https://tureen.localhost/`, so no socket is
  opened. The C and Zig cores are [win/main.c](win/main.c) and
  [win/main.zig](win/main.zig).

### Results

| Impl | .exe KiB | xz KiB | Clean build s | Imports (DLLs) |
|---|---:|---:|---:|---:|
| A — C | 49 | 25 | 0.91 | 5 |
| C — Zig ReleaseSafe | 563 | 128 | 37.66 | 12 |
| C — Zig ReleaseSmall | 69 | 32 | n/a | 11 |
| R — Rust + wry/tao | 613 | 242 | 34.82 (+3.34 fetch) | 15 |
| `WebView2Loader.dll` (x64), needed by all three | 191 | 80 | — | — |

Raw data: [results/windows/build.json](results/windows/build.json).

### Reading the numbers

- **Size gate (VERIFIED for this app, marginal).** Looking only at the
  executable, Zig ReleaseSafe is 47% smaller than Rust after xz (128 vs
  242 KiB), which passes the ≥40% threshold. But all three need
  `WebView2Loader.dll` next to the executable: A and C load it with
  `LoadLibrary`, and R imports it directly. If the loader counts as part of
  the runtime, the gap falls to **36%, below the threshold**. The
  ADR must say whether the loader counts. It could be avoided by linking
  the static loader (MSVC only) or by reimplementing loader discovery
  (**not implemented**; Rust's `webview2-com` also loads the DLL in this
  build).
- **Zig ReleaseSafe on Windows is large** (563 KiB vs 69 KiB for
  ReleaseSmall). It also imports `ntdll.dll`, presumably for the stack-trace
  support behind safety panics (**UNVERIFIED**).
- **Build time:** Zig's 37.7 s includes building the mingw C runtime into
  an empty cache; later builds reuse it. That is a one-time toolchain
  cost, not a cost per project.
- Zig links the Universal CRT (`api-ms-win-crt-*`); A and R link
  `msvcrt.dll`. Both ship with Windows 10 and later.

### Round 2: C++, Go and tuned Zig (build only, 2026-12-09)

Same script, extended ([win/build.sh](win/build.sh)); raw data:
[results/windows-compare/build.json](results/windows-compare/build.json).
All candidates use the same C shim ([win/pal_win.c](win/pal_win.c)):

- C++: [win/main.cpp](win/main.cpp), mingw-w64 g++ 14, `-Os -s
  -fno-exceptions -fno-rtti`, with `libstdc++` and `libgcc` linked
  statically so the executable needs no extra DLL;
- Go: the same [go/main.go](go/main.go) as on Linux, with the shim
  compiled by cgo (`GOOS=windows`, mingw-w64 gcc as the C compiler);
- Zig tuned: [win/main.zig](win/main.zig) plus
  [zig/src/tuned.zig](zig/src/tuned.zig), `ReleaseSafe`.

| Impl | .exe KiB | xz KiB | Clean build s | Imports (DLLs) |
|---|---:|---:|---:|---:|
| A — C | 49 | **25** | 0.85 | 5 |
| A′ — C++ (static `libstdc++`) | 185 | **69** | 1.01 | 5 |
| G — Go + cgo | 1,667 | **612** | 4.55 | 5 |
| C — Zig `ReleaseSafe` (default) | 563 | 128 | 43.08 | 12 |
| C — Zig `ReleaseSafe`, tuned | 87 | **38** | 34.74 | 11 |
| C — Zig `ReleaseSmall` | 69 | 32 | n/a | 11 |
| R — Rust + wry/tao | 613 | 242 | 30.06 | 15 |
| `WebView2Loader.dll`, needed by all | 191 | 80 | — | — |

Reading round 2 on Windows:

- **Tuned Zig drops from 128 to 38 KiB xz** and no longer imports
  `ntdll.dll`. With the loader counted, it is 118 KiB against Rust's
  322 KiB: 63% smaller.
- **C++ is 69 KiB, almost three times C,** because the static C++
  runtime brings code that the dynamic Linux build gets from the system
  library. Which parts take the space was not analyzed (**UNVERIFIED**).
  An MSVC build would use the system's C++ runtime DLLs or `/MT`; not
  measured (needs a Windows host or the MSVC SDK).
- **Go is 612 KiB, 2.5× Rust,** as on Linux.
- None of these binaries were run.

### Still needed on a real Windows host

- Run all three binaries: startup, memory (private working set of the
  process tree, including the WebView2 browser processes) and IPC, with the
  same harness logic as on Linux.
- MSVC ABI builds for R (the default Rust target) and for C (`zig cc`
  `-target x86_64-windows-msvc` needs the Windows SDK).
