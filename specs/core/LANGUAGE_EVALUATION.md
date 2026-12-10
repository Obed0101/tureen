# Language and Toolchain Evaluation

Status: **Decided — hardened C++ core with C ABI boundaries**
([ADR 0004](../decisions/0004-runtime-language.md), accepted 2026-12-09;
results [below](#phase-1-results-c-c-go-and-zig-2026-12-09)).
Research snapshot: 2026-12-08.

## The reframing that matters

Tureen's main storage and toolchain promise — *conventional app authors never
compile native code* — comes from the **prebuilt runtime architecture**, not
from the implementation language. A runtime written in Rust, Zig or C++ is
equally "zero toolchain" for the app author once it is prebuilt, signed and
shared ([RUNTIME_DISTRIBUTION](RUNTIME_DISTRIBUTION.md)).

The language therefore decides:

| Concern | Who pays |
|---|---|
| Memory safety of the IPC and permission boundary | Every user of every Tureen app |
| Runtime binary size and startup | App users |
| Platform integration effort (5 OS backends) | Maintainers |
| Toolchain size, build time, caches | Maintainers, CI, native-plugin authors |
| Language/toolchain churn | Maintainers |
| Contributor pool | Project health |

It does **not** decide the app author's disk usage, as long as the runtime is
prebuilt. Choosing a language on the basis of the Tauri `target/` problem
would be choosing it for the wrong reason.

## Candidates

| Id | Architecture | Platform layer |
|---|---|---|
| A | C++ core | Direct, or reuse `webview/webview` / Saucer (desktop only) |
| B | Pure Zig core and bindings | Own bindings to Cocoa, Win32/COM/WebView2, GTK/WebKitGTK, JNI, UIKit |
| C | Zig core + thin C / Objective-C / Kotlin shims behind a C ABI | Shims per OS; Zig owns core, bridge, policy |
| D | C++ core built with `zig cc`/`zig c++` | As A |
| R | Rust core, prebuilt, reusing `wry` + `tao` for platform integration | Existing 5-platform coverage |

R is included on purpose. Tureen's differentiation (prebuilt runtime, no
per-project compile, unified agent/dev protocol, device loop) does not depend
on avoiding Rust, and an honest evaluation must compare against the most
mature option, not only against Tauri's worst-case storage numbers.

## Evidence summary

Full sourced findings are in the [evidence appendix](#appendix-sourced-findings).
Key facts:

1. **Zig is pre-1.0 and changes substantially every release.** Latest stable
   0.17.1 (2026-11-02). 0.15 rewrote Reader/Writer; 0.16 (April 2026) made I/O
   an explicit interface (`std.Io`) and deprecated `@cImport`; 0.17 removed
   `@cImport` (C translation moved to an external package) and reworked the
   build system. Upgrades are engineering projects, not version bumps.
2. **`std.Io` is real but uneven.** `Io.Threaded` is the documented, tested
   implementation and supports cancellation (cancellation is a request; an
   operation may still complete). The evented backends (io_uring, kqueue,
   Dispatch) have unimplemented paths; there is no Windows evented backend.
   For Tureen this is acceptable: the UI loop is owned by the OS anyway, and
   a bounded thread pool is the planned model.
3. **Zig safety is not Rust safety.** `ReleaseSafe` catches bounds, overflow,
   null unwrap and similar illegal behavior at runtime. It does not prevent
   use-after-free, double free or data races.
4. **Production precedent cuts both ways.** Ghostty shows a Zig core with
   native hosts (Swift/AppKit, GTK) works well and pins one Zig version per
   release. Bun, the largest Zig codebase, shipped a Rust rewrite in Bun 1.4
   (August 2026) after recurring use-after-free and lifetime bugs at the
   native/JS boundary — exactly the kind of boundary Tureen's bridge is.
5. **Interop**: Zig calls C directly; C++ needs `extern "C"` wrappers over
   opaque handles; Objective-C is reachable via `objc_msgSend` (e.g.
   `zig-objc`); COM/WebView2 is doable with ABI-correct vtables but no
   audited pure-Zig WebView2 binding exists; Android WebView is a Java API, so
   every option needs a Kotlin/Java host plus JNI.
6. **Toolchain size**: Zig 0.17.1 archive ≈ 55 MiB (Linux x64) and includes
   Clang 22 for C/C++ and libc support. Rust minimal toolchain ≈ 449 MiB
   installed (2024 measurement); MSVC Build Tools need 2.3–60 GB; Apple CLT
   ≈ 1.3–4 GB. Platform SDKs dominate in every option except pure Linux.
7. **Cross-compilation**: Zig makes code generation and libc trivial for many
   targets, but Apple frameworks, signing and notarization still need Apple
   SDKs and in practice macOS hosts; MSVC ABI C++ remains a vendor-toolchain
   concern. Cross-compiling does not remove the need for real platform CI.
8. **Existing reusable layers**: `wry`/`tao` (MIT OR Apache-2.0 / Apache-2.0)
   cover Windows, macOS, Linux, iOS and Android today. `webview/webview` and
   Saucer cover desktop only and expose C ABIs usable from Zig.

## Decision criteria (fixed before measuring)

Weights are set **now**, before prototypes exist, to avoid choosing criteria
that favor a preferred result.

| Criterion | Weight | Measured by |
|---|---:|---|
| Memory safety of untrusted-input paths | 20 | Language guarantees + fuzzing findings in E2 prototypes |
| Runtime size (minimal, standard profile) | 15 | Stripped, compressed bytes per target |
| Startup to first paint, process-tree RAM | 10 | Benchmark suite, same fixture |
| Platform coverage effort to P0 (3 desktops) and P2 (mobile) | 15 | Prototype effort log, lines of glue, known gaps |
| Maintainer build cost (toolchain, clean/incremental build, cache) | 10 | Benchmark suite storage section |
| Toolchain/API stability over 3 years | 10 | Breaking-change history, pinning strategy cost |
| Plugin story (C ABI ergonomics, cross-compiling plugins) | 10 | Reference plugin in C, C++, Zig, Rust |
| Contributor pool and ecosystem | 10 | Qualitative, sourced |

## Current assessment (before experiments)

Scores are engineering judgment from the research, 1–5, not measurements.

| Criterion | A C++ | B Zig | C Zig+shims | D C++/zig cc | R Rust+wry |
|---|---:|---:|---:|---:|---:|
| Memory safety | 2 | 3 | 3 | 2 | 5 |
| Runtime size potential | 4 | 4 | 4 | 4 | 3 |
| Startup / RAM | 3 | 3 | 3 | 3 | 3 |
| Platform coverage effort | 3 | 1 | 3 | 3 | 5 |
| Maintainer build cost | 2 | 5 | 4 | 4 | 2 |
| Toolchain/API stability | 5 | 2 | 3 | 4 | 5 |
| Plugin story | 4 | 3 | 4 | 4 | 4 |
| Contributor pool | 4 | 2 | 3 | 3 | 5 |
| **Weighted (out of 500)** | **325** | **285** | **335** | **325** | **410** |

What this says, honestly:

- On today's evidence, **R (Rust core on wry/tao, distributed prebuilt)** is
  the lowest-risk choice. Its weaknesses are runtime size (wry/tao and the
  Rust std add weight) and maintainer build cost — and the latter does not
  reach app authors in Tureen's architecture.
- **C (Zig core + thin shims)** is the most promising non-Rust option. It can
  win on runtime size, maintainer toolchain and build simplicity, and on a
  small, explicit codebase. It loses on safety guarantees, ecosystem and
  stability.
- **B (pure Zig)** loses mainly on platform effort and is not recommended;
  where Zig fits, C covers it, using shims only where they save real work.
- **A/D** are useful as a size floor (desktop) but bring C++'s safety profile
  without a coverage advantage over R.

**Zig can still win**, and the experiments are designed to give it a fair
chance: if C produces a runtime that is materially smaller (target: ≥ 40 %
smaller per target, compressed) with equal startup and RAM, survives the same
fuzzing campaign, and reaches three desktop platforms with reasonable effort,
the size and simplicity advantages can outweigh the safety gap, especially
with the mitigations in [SECURITY_MODEL](../security/SECURITY_MODEL.md#memory-safety).

## Hybrid that keeps both doors open

Whatever wins, these decisions hold:

- The **platform abstraction is a C ABI** ([ARCHITECTURE](ARCHITECTURE.md#platform-abstraction)),
  so a backend can be replaced (for example a Zig core using a Rust-built
  Android backend, or the reverse) without changing the bridge or SDK.
- The **plugin ABI is C**, so plugins never depend on the core language.
- The **CLI** is a separate program. It can be written in the same language as
  the core or in another; it must be a single self-contained binary without a
  Node dependency. Decided in [ADR 0005](../decisions/0005-cli-language.md)
  (2026-12-10): hardened C++, like the runtime. Experiment E9 measured Zig
  smaller but slower at the download-and-verify task, with no public audit
  of its cryptography ([E9 results](../../experiments/phase1/e9/RESULTS.md)).

## Experiments (Phase 1)

All builds run on remote build machines and CI runners, never on developer
laptops or shared servers, and with pinned toolchains.

| Id | Experiment | Output |
|---|---|---|
| E1 | Hello-window + navigate + one IPC round trip in C, R and A on Linux; then macOS and Windows on real hosts | Binary size, startup, RAM, LOC, build time, toolchain/cache size |
| E2 | Bridge prototype with envelope decoder, JSON parser and dispatch in C and R; 24 h coverage-guided fuzzing each (dropped after ADR 0004 was accepted; 20 min runs done) | Crash/bug count, sanitizer findings |
| E3 | Cancellation during window close, 10k in-flight calls, stream with backpressure | Correctness, leaks |
| E4 | Module selection: profiles vs link kit vs loadable modules | Size per profile, build time, complexity |
| E5 | Binary channel per platform (scheme bodies, WebView2 SharedBuffer, Android web messages) | Throughput and p99 latency by payload size |
| E6 | Serialization: JSON vs CBOR vs raw for realistic payloads | Encode/decode time incl. JS decoder size |
| E7 | Asset pack compression: zstd vs brotli vs none | Ratio, decoder size, startup impact |
| E8 | Android host (Kotlin + JNI) and iOS host (Swift/ObjC) skeletons for C and R | Effort and glue size |
| E9 | CLI prototype in C++, Go, Rust and Zig: HTTPS with a private CA, BLAKE3, Ed25519, zstd (added 2026-12-10 for [ADR 0005](../decisions/0005-cli-language.md)) | Size, startup, fetch time, memory, dependencies, rejection checks |

Acceptance for Phase 2: a signed ADR selecting the core language with the
measured table filled in and every criterion addressed.

## Phase 1 results: C, C++, Go and Zig (2026-12-09)

On 2026-12-09 the maintainers asked for a decision between **C, C++, Go
and Zig**, with no new platform languages (no Swift). Rust stays in the
tables as the reference. All numbers are Linux x64 measurements or
Windows x64 cross-builds of hello-world prototypes; none is a Tureen
benchmark. macOS was not measured.

### Measured

| | C | C++ | Go | Zig `ReleaseSafe`, tuned | Rust + wry/tao |
|---|---:|---:|---:|---:|---:|
| Linux binary, xz KiB ([E1](../../experiments/phase1/e1/RESULTS.md#round-2-c-go-and-a-tuned-zig-build-run-5-2026-12-09)) | 3.8 | 4.5 | 570 | 3.8 | 245 |
| Windows `.exe`, xz KiB, plus 80 KiB loader for all ([E1](../../experiments/phase1/e1/RESULTS.md#round-2-c-go-and-tuned-zig-build-only-2026-12-09)) | 25 | 69 | 612 | 38 | 242 |
| Linux startup median, ms | 229 | 235 | 231 | 231 | 234 |
| Linux process-tree PSS, MB | 263.2 | 262.0 | 264.2 | 263.0 | 263.7 |
| Clean build, Linux, s | 0.65 | 0.97 | 4.05 | 2.98 | 49.86 |
| Toolchain installed, MiB | system GCC | system GCC | 233 | 357 | 620 |
| E2 bridge, 20 min fuzzing ([E2](../../experiments/phase1/e2/RESULTS.md#round-2-c-and-go-2026-12-09)) | not written | 0 findings (ASan, UBSan) | 0 findings | 0 findings (default `ReleaseSafe`, ASan) | 0 findings |
| E2 bridge lines | — | 430 | 585 | 508 | 490 |

Startup and memory differences are inside the run-to-run noise (WebKit
dominates). The default Zig `ReleaseSafe` build was 76 KiB and carried a
256 KiB thread-local block per thread; both came from standard-library
defaults and are removed by two declarations
([tuned.zig](../../experiments/phase1/e1/zig/src/tuned.zig)) without
turning safety checks off. The same fix works on Android: the tuned Zig
JNI core is 4.2 KiB xz on arm64-v8a with no thread-local block, and the
APK is 80 KiB instead of 562 KiB
([E8](../../experiments/phase1/e8/RESULTS.md); built, not run on a device).

### Per desktop platform

| Platform | C | C++ | Go | Zig |
|---|---|---|---|---|
| Linux (WebKitGTK, a C API) | Direct (measured) | Direct (measured) | Needs a C layer for callbacks (measured) | Direct `extern` declarations (measured) |
| Windows (WebView2, a COM API) | C COM vtables, 142-line shim (built, not run) | The SDK's native language; same shim or C++ COM helpers (built, not run) | Through the C shim with cgo (built, not run) | Through the C shim (built, not run) |
| macOS (WKWebView, an Objective-C API) | Objective-C runtime calls or a `.m` file | Objective-C++ (`.mm`), compiled by the same Apple clang | cgo plus an Objective-C file | `objc_msgSend` by hand or an Objective-C file |

macOS rows are **UNVERIFIED** (no Mac run). Every option needs some
Objective-C on macOS; only C++ can use it in the same source files.

### Assessment after measurement

Same criteria and weights as [above](#decision-criteria-fixed-before-measuring),
updated with the results. Scores are engineering judgment, 1–5.

| Criterion (weight) | C | C++ | Go | Zig tuned | Rust |
|---|---:|---:|---:|---:|---:|
| Memory safety (20) | 1 | 3 (hardened) | 4 | 3 | 5 |
| Runtime size (15) | 5 | 4 | 1 | 5 | 3 |
| Startup / RAM (10) | 4 | 4 | 4 | 4 | 4 |
| Platform coverage effort (15) | 3 | 4 | 2 | 3 | 5 |
| Maintainer build cost (10) | 4 | 3 | 4 | 4 | 2 |
| Toolchain/API stability (10) | 5 | 5 | 5 | 2 | 5 |
| Plugin story, C ABI (10) | 5 | 4 | 2 | 4 | 4 |
| Contributor pool (10) | 4 | 4 | 4 | 2 | 5 |
| **Weighted (out of 500)** | **360** | **380** | **315** | **340** | **430** |

What this says:

- **Go is out.** Its binary is 570–612 KiB compressed, 2.3–2.5× Rust and
  about 150× C, because the Go runtime ships in every binary. Every
  platform API needs a C or Objective-C layer through cgo, and Go plugins
  would each carry a runtime. Its memory safety does not make up for this.
- **C, C++ and tuned Zig give the same runtime size and speed** on Linux
  (about 4 KiB for this app). Size no longer separates them; safety,
  platform fit and stability do.
- **C++ fits the three desktop APIs best:** WebView2 is a C++ COM API,
  WKWebView is reachable from Objective-C++ in the same file, and
  WebKitGTK is plain C. RAII manages COM references and Objective-C
  objects, which is where lifetime bugs at the native boundary come from.
  Its weakness is safety by default. Hardened builds close most of that
  gap: with standard-library assertions, `_FORTIFY_SOURCE` and trapping
  undefined-behavior checks, C++ stopped 6 of 7 test bugs with GCC and
  7 of 7 with Clang and libc++, as Zig `ReleaseSafe` did, for +0.6 KiB xz
  and no measured speed cost
  ([hardening](../../experiments/phase1/hardening/RESULTS.md)). The
  remaining gap is unsigned wraparound, which C++ allows; the compiler
  check for it fires inside libstdc++ on valid input. On Windows with
  the MSVC ABI (run under Wine), Microsoft's `cl` stopped only 2 of 7;
  `clang-cl` with the MSVC STL stopped 5 of 7, or 6 with the unsigned
  check, and no Windows build stopped the `memcpy` overflow before it
  happened. This moves the C++ safety score from 2 to 3.
- **Zig is the strongest alternative.** `ReleaseSafe` has run-time
  bounds and overflow checks on by default, including unsigned overflow,
  with a message on failure, and its toolchain cross-compiles. Against it: pre-1.0 releases break APIs, the
  contributor pool is small, and the defaults needed tuning.
- **C ties C++ on the score** but needs hand-written COM vtables and
  Objective-C runtime calls, with no RAII. It is the best language for
  the C ABI layers (plugins, platform shims), not for the whole runtime.
- Rust still scores highest. It is kept only as the reference, at the
  maintainers' request.

---

## Appendix: sourced findings

Snapshot 2026-12-08. **VERIFIED** = read in primary documentation, source,
package metadata or an author's own measurement (not reproduced by Tureen).
**REPORTED** = community or secondary account. **UNVERIFIED** = inference or
missing measurement.

### 1. Zig: current release, I/O, and maintenance

| Topic | Finding |
|---|---|
| Stable and development | **VERIFIED:** Latest stable **0.17.1**, dated **2026-11-02** in the download index; the announcement is dated **November 3** and describes a regression/upgrade-blocker patch. Latest **published** master build visible at the cutoff: **`0.18.0-dev.1452+1261d08ff`**, **December 4**; this is not a claim about the newest commit. The December 4 devlog discusses package-conflict handling and package-instance options. The canonical repo moved from GitHub to Codeberg; old GitHub issue state is not authoritative for master. [Download index](https://ziglang.org/download/), [0.17.1 announcement](https://ziglang.org/news/0.17.1-released/), [2026 devlog](https://ziglang.org/devlog/2026/), [repository migration](https://ziglang.org/news/migrating-from-github-to-codeberg/) |
| What “async is back” means | **VERIFIED:** The old language-level `async`/`await` did **not** return in its old form. **0.16.0** introduced explicit `std.Io` and library calls such as `io.async` and `Future.await`; callers pass an I/O implementation. `Future` handles one task, `Group` handles multiple tasks, `Select` waits for completions, and `Batch` works at the operation level. `async` allows the implementation to run work immediately; do not assume parallelism or interchange it with `concurrent`. [Original async tracking issue](https://github.com/ziglang/zig/issues/18873), [0.16 I/O contract](https://ziglang.org/download/0.16.0/release-notes.html#IO-as-an-Interface), [0.17.1 `Io.zig` source mirror](https://izrino.github.io/zig-docs/en/0.17.1/std/Io/) |
| Cancellation and threaded I/O | **VERIFIED:** `Io.Threaded` is the default in the documented process initialization path and is the release-documented, tested implementation. Multithreaded builds support task concurrency and cancellation; single-threaded mode does not. Cancellation is requested, not guaranteed: an operation can return `error.Canceled` at a cancellation point **or complete successfully despite the request**. The caller still owns any successful result or side effect. Cancellation in Zig’s I/O layer does not by itself cancel a foreign callback or eliminate its lifetime obligations. [0.16 cancellation and Threaded documentation](https://ziglang.org/download/0.16.0/release-notes.html#Cancelation), [0.17.1 source mirror](https://izrino.github.io/zig-docs/en/0.17.1/std/Io/) |
| Evented I/O | **VERIFIED:** In **0.17.1** source, `Evented` selects stackful fiber implementations where supported: **`Uring` on Linux**, **`Kqueue` on the listed BSDs**, **`Dispatch` on Apple platforms**, and no Windows evented backend through this alias. Linux `Uring` still wires IP listen/accept/connect and lookup to unavailable implementations; `Kqueue` still contains unfinished paths. This is **missing implementation**, not a limit of those OS APIs. **UNVERIFIED:** I found no primary evidence that the December master build closes those gaps or makes Evented a supported cross-platform default. [0.17.1 `Io.zig` source mirror](https://izrino.github.io/zig-docs/en/0.17.1/std/Io/), [`Uring.zig`](https://izrino.github.io/zig-docs/en/0.17.1/std/Io/Uring/), [`Kqueue.zig`](https://izrino.github.io/zig-docs/en/0.17.1/std/Io/Kqueue/), [upstream experimental-backend notes](https://ziglang.org/devlog/2026/) |
| Allocators and safety | **VERIFIED:** Zig conventionally takes an explicit `Allocator`; it does not manage lifetimes. Arena, fixed-buffer, debug/testing, and libc-backed allocation are separate choices. **0.16** made `ArenaAllocator` thread-safe and lock-free and removed the generic `ThreadSafeAllocator` wrapper. **0.17** added `SafeAllocator` diagnostics. **ReleaseSafe** keeps checks for cases such as checked slice bounds, ordinary integer overflow, and checked optional unwraps; checks can be disabled in scope. It is **not** a borrow checker: it does not generally prevent dangling pointers, use-after-free, double free, leaks, or data races, and does not check foreign code. Safe Rust enforces ownership and borrowing restrictions; unsafe Rust and FFI still require manual validation. [Zig 0.17.1 language reference](https://ziglang.org/documentation/0.17.1/), [0.16 allocator changes](https://ziglang.org/download/0.16.0/release-notes.html), [0.17 allocator changes](https://ziglang.org/download/0.17.0/release-notes.html), [Rust ownership](https://doc.rust-lang.org/book/ch04-00-understanding-ownership.html), [unsafe Rust](https://doc.rust-lang.org/book/ch20-01-unsafe-rust.html) |
| Build and packages | **VERIFIED:** `build.zig` defines the build graph; `build.zig.zon` declares dependency metadata, including hashed remote sources or local paths. The official package manager debuted in **0.11**, without a mandatory central registry. **0.16** introduced project-local `zig-pkg` sources and canonically compressed global package archives. **0.17** split configuration from execution, introduced a **Build Server Protocol**, and moved package-management functions into the build system. `zig fetch` populates the global cache; `--save` also populates the local package path; `zig build` fetches into both. The build protocol is useful tooling infrastructure, not Tureen’s CLI JSON, MCP, or device protocol. [0.11 package manager](https://ziglang.org/download/0.11.0/release-notes.html), [0.16 package changes](https://ziglang.org/download/0.16.0/release-notes.html), [0.17 build-system changes](https://ziglang.org/download/0.17.0/release-notes.html) |
| Cache size behavior | **VERIFIED:** On Linux the usual global path is **`~/.cache/zig`**; `zig env` is authoritative for the machine. Distinguish global reusable artifacts and package archives, project **`.zig-cache`** build artifacts, and project **`zig-pkg`** source trees. Global and local build paths can be overridden with `ZIG_GLOBAL_CACHE_DIR` and `ZIG_LOCAL_CACHE_DIR`. Upstream master docs still say automatic build-cache garbage collection is unimplemented. **UNVERIFIED:** There is no defensible “typical Zig cache size” for Tureen without fixing targets, versions, configurations, dependencies, and retention. [Linux path example](https://ziglang.org/download/0.12.0/release-notes.html), [0.17 package changes](https://ziglang.org/download/0.17.0/release-notes.html), [current build-cache docs](https://ziglang.org/documentation/master/build.html) |
| Self-hosted backend and incremental compilation | **VERIFIED:** **0.15.1** made the self-hosted **x86-64** backend the Debug default on supported targets, with Windows, NetBSD, and OpenBSD exceptions in that release; upstream still listed making it the Windows default on the **0.17** roadmap. **0.16** improved incremental analysis, including with LLVM, but LLVM object emission was not made incremental and known correctness bugs kept the feature off by default. **0.17** recommends **`-fincremental --watch`** for most x86-64 Linux projects with the new ELF linker; Mach-O, AArch64, and incrementality without watch remained roadmap items in the release notes. A no-op cache hit is not an edited rebuild. [0.15.1 backend](https://ziglang.org/download/0.15.1/release-notes.html), [0.16 incremental status](https://ziglang.org/download/0.16.0/release-notes.html#Incremental-Compilation), [0.17 incremental status and roadmap](https://ziglang.org/download/0.17.0/release-notes.html) |
| Breakage cadence | **VERIFIED:** **0.11 (2023)** introduced the package manager; **0.12–0.14 (2024–25)** evolved build APIs, including `LazyPath` and module handling; **0.15 (2025)** substantially rewrote Reader/Writer; **0.16 (April 2026)** changed I/O, process, networking and synchronization interfaces and deprecated `@cImport`; **0.17 (October 2026)** removed it, reworked builds, and changed some `@bitCast` behavior without necessarily producing compiler errors. **UNVERIFIED — Implication:** Budget upgrades as engineering work, not routine patch bumps. Pin compiler, translator, and bindings together; test behavior as well as compilation. [Official version dates](https://ziglang.org/download/index.json), [0.12 notes](https://ziglang.org/download/0.12.0/release-notes.html), [0.14 notes](https://ziglang.org/download/0.14.0/release-notes.html), [0.15.1 notes](https://ziglang.org/download/0.15.1/release-notes.html), [0.16 notes](https://ziglang.org/download/0.16.0/release-notes.html), [0.17 notes](https://ziglang.org/download/0.17.0/release-notes.html) |

#### Production lessons, not language popularity

| Project | What the team’s own sources establish |
|---|---|
| **Bun** | **VERIFIED:** Historical production Zig user, **not** a current Zig-runtime endorsement. Jarred Sumner credits Zig with making the original project feasible, but documents lifetime errors and leaks around manual memory management, JavaScriptCore and native callbacks, despite safeguards including ASan in CI and ReleaseSafe on Windows. **Bun 1.4, August 20, 2026**, shipped the Rust rewrite. This is evidence about Bun’s workload and experience, not a general Zig defect rate. **REPORTED:** Two HN threads show disagreement about how broadly to generalize from the rewrite. [Bun’s July engineering write-up](https://bun.com/blog/bun-in-rust), [Bun 1.4](https://bun.sh/blog/bun-v1.4), [HN discussion](https://news.ycombinator.com/item?id=48837877), [HN response discussion](https://news.ycombinator.com/item?id=48843352) |
| **TigerBeetle** | **VERIFIED:** The team describes using fixed-capacity Zig collections and budgeting memory up front rather than allocating dynamically during transaction processing. Its client build uses language-specific tooling and a Zig-built native library. **UNVERIFIED — Lesson for Tureen:** Explicit allocation is valuable where bounds can be designed; it is not a reason to copy a database allocation strategy into all UI and plugin paths. [TigerBeetle engineering post, October 2022](https://tigerbeetle.com/blog/2022-10-12-a-database-without-dynamic-memory/), [project build guide](https://github.com/tigerbeetle/tigerbeetle/blob/main/docs/internals/HACKING.md) |
| **Ghostty** | **VERIFIED:** Shared Zig core, Swift/AppKit/SwiftUI with a C API on macOS, and Zig using GTK’s C API on Linux. Its build docs guarantee only a specific Zig version per release and list **0.15.2 for Ghostty 1.3.x**; there is a dedicated **0.16 migration** issue. This is direct precedent for choosing the best host language per OS and pinning Zig independently. [Architecture](https://ghostty.org/docs/about), [compiler version policy](https://ghostty.org/docs/install/build), [migration issue](https://github.com/ghostty-org/ghostty/issues/12228) |

### 2. Interop and what cross-compilation actually buys

| Boundary | Feasibility and qualification |
|---|---|
| **C / C++** | **VERIFIED:** **0.16** deprecated `@cImport` in favor of translating headers from the build; **0.17** removed it and deprecated the built-in `Step.TranslateC` in favor of the independently versioned official **`translate-c` package**. This is C translation, not a C++ class/template/exception importer. Compile C++ separately and expose `extern "C"` functions over opaque handles; merely wrapping a C++ header in `extern "C"` does not make its types C-compatible. **UNVERIFIED — Design:** Keep allocation/free pairs, callback teardown, and error conversion on their owning side. Do not put STL types, Zig errors, or exceptions on the shared ABI. [0.17 C translation migration](https://ziglang.org/download/0.17.0/release-notes.html#C-Translation-Moving-to-External-Package), [Zig C ABI reference](https://ziglang.org/documentation/0.17.1/), [Clang ABI compatibility](https://clang.llvm.org/docs/MSVCCompatibility.html) |
| **Apple / Objective-C** | **VERIFIED:** Zig can call the ObjC runtime through typed message sends such as `objc_msgSend`; [`zig-objc`](https://github.com/mitchellh/zig-objc) provides a typed wrapper, targets released Zig versions, and documents SDK discovery or manual paths. Zig’s Darwin target and bundled system headers are not the complete Apple SDK. A basic no-framework Mach-O or supported libc link is different from an AppKit/WebKit link: the latter needs matching target framework stubs and, when compiling code that includes them, headers. Target stubs/headers can be supplied from Linux; this is not a technical impossibility. A successful link does not prove SDK redistribution rights, code signing/notarization, device deployment, or runtime behavior. **UNVERIFIED — Recommendation:** Use Apple-native release CI and keep SDK provenance explicit; do not equate a third-party SDK mirror with permission to redistribute Apple’s SDK. [Zig target support](https://ziglang.org/intro/platform-support/), [0.17 Darwin headers](https://ziglang.org/download/0.17.0/release-notes.html), [cross-SDK project and its scope](https://github.com/hexops-graveyard/mach-system-sdk), [Apple signing](https://developer.apple.com/developer-id/), [Apple distribution workflow](https://developer.apple.com/documentation/xcode/creating-a-workflow-that-builds-your-app-for-distribution) |
| **Windows / Win32 and COM** | **VERIFIED:** [`zigwin32`](https://github.com/marlersoft/zigwin32) generates Win32 bindings. WebView2 additionally needs SDK-specific interfaces, IIDs and callback declarations; generic Win32 bindings do not establish that those are covered. COM’s `IUnknown` layout and reference-counting contract can be represented by ABI-correct Zig vtables. WebView2 runs on an STA UI thread with a message pump. Correct calling conventions, interface version negotiation, reference counting, callback retention and teardown are **engineering work**; C++ is not a requirement for calling COM. **UNVERIFIED:** No audited, complete pure-Zig WebView2 surface for Tureen’s needs was established. [Microsoft `IUnknown`](https://learn.microsoft.com/en-us/windows/win32/api/unknwn/nn-unknwn-iunknown), [WebView2 interfaces](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/environment-controller-core), [threading model](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/threading-model) |
| **Linux / GTK and WebKitGTK** | **VERIFIED:** Both are callable through C ABIs. Zig can translate headers with target include paths and use the link flags from `pkg-config`, or use generated bindings; [`zig-gobject`](https://github.com/ianprime0509/zig-gobject) documents testing on Zig **0.17.0**. Choose the toolkit and WebKitGTK pair explicitly: e.g. GTK3 with `webkit2gtk-4.1` or GTK4 with `webkitgtk-6.0`. Zig’s bundled libc support is not a sysroot containing GTK, WebKitGTK, and their transitive libraries. Cross-linking a desktop host needs target development files; running it needs the corresponding runtime. [webview backend dependencies](https://github.com/webview/webview#library-dependencies), [Zig platform support](https://ziglang.org/intro/platform-support/), [Debian WebKitGTK packages](https://packages.debian.org/trixie/amd64/libwebkit2gtk-4.1-0) |
| **Mobile** | **VERIFIED:** iOS exposes `WKWebView`; Android’s WebView is `android.webkit.WebView`, an Android SDK API, not an NDK-native widget. Native Android code can interoperate through JNI. Wry already supplies iOS support and documents its Android Kotlin/activity integration; Tauri’s mobile workflow calls for the associated Apple and Android SDK tooling. **UNVERIFIED — Implication:** For a Zig or C++ core, use a thin ObjC/Swift host on iOS and Kotlin/Java/JNI host on Android rather than treating “pure native core” as “no platform-language or packaging code.” [Apple `WKWebView`](https://developer.apple.com/documentation/webkit/wkwebview), [Android WebView](https://developer.android.com/reference/android/webkit/WebView), [Android NDK concepts](https://developer.android.com/ndk/guides/concepts), [Wry](https://github.com/tauri-apps/wry), [Tauri prerequisites](https://v2.tauri.app/start/prerequisites/) |

#### C++ path: library choice and compiler choice are independent

- **VERIFIED — `webview/webview`:** Desktop C/C++ library with a C ABI and two-way JavaScript bindings. Its documented backends are WebView2, Cocoa/WebKit, and GTK/WebKitGTK; the general compiler floor is C++11 and the Windows backend requires C++14. Its desktop platform list is not evidence of mobile coverage. It is a suitable minimal control for A, or a shim candidate for C. [Source, prerequisites and supported backends](https://github.com/webview/webview)
- **VERIFIED — Saucer:** Desktop C++ library; the README’s example pins **v8.0.5**. It exposes a C interface and offers Win32/WebView2, Cocoa/WKWebView and GTK4/WebKitGTK, plus a Qt alternative. The native GTK build adds dependencies including libadwaita and JSON-GLib; its default Windows build requests `WebView2LoaderStatic.lib`. Saucer’s own **~250 KB** small-binary example is not a feature-matched Tureen measurement. **UNVERIFIED:** Do not assume its default Windows build is a drop-in Zig/MinGW build. [Saucer README](https://github.com/saucer/saucer), [C bindings](https://github.com/saucer/bindings), [CMake backend definitions](https://github.com/saucer/saucer/blob/master/CMakeLists.txt)
- **VERIFIED — C++20/23 modules:** Named modules work on supported compiler/generator combinations, not uniformly. **CMake 4.5.1** documents dependency scanning on supported MSVC, Clang and GCC versions; standard-library `import std` has a narrower compiler/STL matrix, is gated in CMake, and currently requires a Ninja generator. Visual Studio generators cannot build BMIs for imported targets. **UNVERIFIED — Recommendation:** Do not require modules or `import std` for Tureen’s cross-platform core. Conventional headers let the project qualify platform integration without also qualifying every scanning and BMI path. [CMake modules support and limitations](https://cmake.org/cmake/help/latest/manual/cmake-cxxmodules.7.html), [Clang C++ status](https://clang.llvm.org/cxx_status.html)
- **VERIFIED — `zig cc` / `zig c++`:** Zig **0.17** embeds **Clang 22.1.8** and packages libc++ and associated runtime sources. It is a practical cross C/C++ driver where target runtime support is present; Zig supplies, for example, musl, versioned glibc link support, and MinGW-w64 components. That neither supplies Apple UI frameworks nor makes GNU-target C++ ABI/STL objects compatible with MSVC libraries. Clang’s **MSVC-target** mode is a separate path, with ABI caveats and the need to qualify Microsoft headers, libraries, CRT/STL, and linker behavior. Upstream’s Zig issue for `-lc++` with the MSVC ABI was still open when read. **UNVERIFIED — Recommendation:** Use D selectively for controlled targets such as Linux or Windows GNU; retain the vendor runner/toolchain for vendor-bound SDKs and libraries. [Zig 0.17 toolchain notes](https://ziglang.org/download/0.17.0/release-notes.html), [Clang MSVC compatibility](https://clang.llvm.org/docs/MSVCCompatibility.html), [Zig issue #5312](https://github.com/ziglang/zig/issues/5312), [Uber’s production cross-toolchain account](https://www.uber.com/mx/en/blog/bootstrapping-ubers-infrastructure-on-arm64-with-zig/)

#### WebView2 without MSVC

| Path | What is established |
|---|---|
| **Microsoft dynamic loader** | **VERIFIED:** The NuGet SDK supplies native header/IDL and a small architecture-specific **`WebView2Loader.dll`**. It locates the runtime; it is **not** the browser engine. Resolving its exported functions at runtime avoids linking the vendor’s static archive. Pair it with the matching architecture and still detect/provision the Evergreen or Fixed Version runtime. [Microsoft distribution](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution), [loader documentation](https://learn.microsoft.com/en-us/microsoft-edge/webview2/how-to/static), [Wails’ non-MSVC loader implementation](https://github.com/wailsapp/go-webview2) |
| **Microsoft static loader** | **VERIFIED:** Microsoft documents `WebView2LoaderStatic.lib` for its Visual Studio path; that can remove the loader DLL from the app package, not the WebView2 Runtime requirement. `webview/webview` documents the official static loader as usable with Visual C++ but **not MinGW-w64** in its supported path. **UNVERIFIED:** No evidence establishes a supported drop-in link with Zig’s Windows GNU target. This is a vendor archive/ABI/toolchain qualification issue, not a COM limitation or a claim that every alternative COFF link is impossible. **VERIFIED (link only, 2026-12-10):** the hardened E1 prototype links `WebView2LoaderStatic.lib` with `clang-cl` and Microsoft's linker from the MSVC build tools, without a Visual Studio install (+17 KiB xz, no loader DLL); running it on Windows is **UNVERIFIED** ([results](../../experiments/phase1/hardening/RESULTS.md#webview2-static-loader)). [Microsoft static loader instructions](https://learn.microsoft.com/en-us/microsoft-edge/webview2/how-to/static), [webview MinGW requirements](https://github.com/webview/webview#mingw-w64-requirements) |
| **Alternative loader and headers** | **VERIFIED:** `webview/webview` has a fallback loader; by default it prefers a loadable Microsoft DLL, then uses its own implementation. Its source still includes the SDK’s `WebView2.h`. Thus an alternative loader does **not** remove the need for interface descriptions at build time. For Zig, prefer C-compatible declarations or a small shim rather than assuming MSVC-specific header constructs translate. **UNVERIFIED — Qualification:** Test pinned headers, callback vtables and IIDs, x64/ARM64, missing-runtime behavior, and startup/teardown on Windows before accepting either non-MSVC path. [Loader source](https://github.com/webview/webview/blob/master/core/include/webview/detail/platform/windows/webview2/loader.hh), [MinGW build support](https://github.com/webview/webview#mingw-w64-requirements), [Microsoft threading rules](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/threading-model) |
| **Licensing** | **VERIFIED:** The Microsoft-published NuGet package **`Microsoft.Web.WebView2` 1.0.4370.26**, dated **2026-11-21**, links to a **BSD-3-Clause-style license** allowing source and binary redistribution subject to copyright/conditions/disclaimer retention and non-endorsement. That is the license text for the **pinned SDK package**, not a license for the Edge browser or the separately distributed WebView2 Runtime. Follow Microsoft’s separate runtime distribution terms and preserve the pinned package notice. [NuGet package metadata](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4370.26), [package license text](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4370.26/License), [runtime distribution](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution) |

### 3. Footprint and compile-time evidence

**Separate the numbers:** download bytes, installed compiler/SDK, shared source/artifact caches, project build outputs, shipped executable, installer, and system WebView are different buckets.

| Item | Evidence |
|---|---|
| **Zig 0.17.1** | **VERIFIED:** Official archives: Linux x64 **55 MiB** (**57,411,036 bytes**), macOS arm64 **51 MiB**, macOS x64 **57 MiB**, Windows x64 ZIP **96 MiB**. Arch Linux’s x64 **0.17.1-1**, built **2026-11-07**, reports **25.5 MB packaged / 204.7 MB installed**, excluding separate distro dependencies. **UNVERIFIED:** The installed size of the exact upstream tarball was not established; the Arch package is not that extraction. [Upstream sizes and checksums](https://ziglang.org/download/index.json), [Arch package metadata](https://archlinux.org/packages/extra/x86_64/zig/) |
| **Rustup minimal + host std** | **VERIFIED:** `minimal` already includes **`rustc`, `cargo`, and host `rust-std`**; additional target std libraries and tools are separate. Latest upstream stable as of cutoff was **Rust 1.100.0, 2026-11-12**. **REPORTED:** A Linux x64 **Rust 1.77.1** measurement from March 2024 gave **449 MiB installed** for minimal versus **1.2 GiB** for default; its minimal component downloads sum to **~108 MiB**. **UNVERIFIED:** This is not a current 1.100.0 measurement. [Rustup profiles](https://rust-lang.github.io/rustup/concepts/profiles.html), [Rust 1.100.0 release](https://blog.rust-lang.org/2026/11/12/Rust-1.100.0/), [dated measurement and component log](https://www.reddit.com/r/learnrust/comments/1bs5mln/) |
| **Tauri `target/debug` vs. `target/release`** | **VERIFIED:** Cargo separates profiles and target triples; default dev uses debug information and incrementality, while default release disables incremental compilation and debug info. These directories contain dependency/build artifacts, not just the executable. **REPORTED:** Multi-GB output was seen in two distinct Tauri threads: **7 GB `target/debug`** (May 2025 Reddit) and **22 GB total** across debug/release plus desktop/Android targets (April 2025 GitHub). **UNVERIFIED:** No representative same-project debug/release directory measurement was established. Neither anecdote yields a typical release-directory size, and release executable benchmarks cannot fill that gap. [Cargo profiles](https://doc.rust-lang.org/cargo/reference/profiles.html), [build-cache layout](https://doc.rust-lang.org/cargo/reference/build-cache.html), [7 GB report](https://www.reddit.com/r/tauri/comments/1l08rgc/why_is_my_tauri_targetdebug_folder_7gb_is_this/), [22 GB report](https://github.com/orgs/tauri-apps/discussions/13179), [Tauri release binary benchmarks](https://tauri-apps.github.io/benchmark_results/) |
| **`~/.cargo/registry`** | **VERIFIED:** Cargo stores index data, crate archives and extracted sources; this is shared across projects and is separate from `target/`. Current Cargo has age-based global-cache GC, not a fixed byte quota. **REPORTED:** Two registry threads include a **~12 GB** long-lived example and **28 GB** and larger outliers. These are not fresh Tauri installs or a population estimate. [Cargo home](https://doc.rust-lang.org/cargo/guide/cargo-home.html), [global-cache policy](https://doc.rust-lang.org/cargo/reference/config.html#global-caches), [multi-year examples](https://www.reddit.com/r/rust/comments/1j5k2pb/), [28 GB example](https://www.reddit.com/r/rust/comments/1xy4z4w/dont_forget_to_check_your_cargoregistry_size_too/) |
| **Clang/LLVM on Linux** | **VERIFIED:** Debian sid amd64 **LLVM 21.1.8** package examples, download → installed: `clang-21` driver **135.9 → 495 kB**; `llvm-21` tools **18,159.5 → 87,014 kB**; `libllvm21` **27,584.4 → 136,221 kB**. These compiler/tool packaging units are **not** a complete C++ install: dependencies, the linker/STL, headers and SDK are extra. For scale, the Debian trixie amd64 **WebKitGTK shared-library package alone** is about **97,000 kB installed** for either API family, before its dependencies. [Clang](https://packages.debian.org/sid/amd64/clang-21), [LLVM tools](https://packages.debian.org/sid/llvm-21), [LLVM runtime](https://packages.debian.org/sid/amd64/libllvm21), [WebKitGTK 4.1](https://packages.debian.org/trixie/amd64/libwebkit2gtk-4.1-0), [WebKitGTK 6.0](https://packages.debian.org/trixie/amd64/libwebkitgtk-6.0-4) |
| **MSVC Build Tools / Apple CLT** | **VERIFIED:** Microsoft’s **Visual Studio 2026 Build Tools** requirement is **2.3–60 GB available disk**, feature-dependent; it is not the exact installed size of the C++ workload. Apple CLT includes Clang and a macOS SDK; it is not full Xcode or the iOS distribution toolchain. **REPORTED:** A CLT installation with macOS **26.5/27.0** SDKs measured **~1.3 GB** allocated; a separate **CLT 15.3** report gave **4.02 GB** from package inspection. Different release and measurement methods; not a sizing range for one install. [Microsoft system requirements](https://learn.microsoft.com/en-us/visualstudio/releases/2026/vs-system-requirements), [Microsoft workload components](https://learn.microsoft.com/en-us/visualstudio/install/workload-component-id-vs-build-tools?view=vs-2026), [Apple CLT scope](https://developer.apple.com/documentation/xcode/installing-the-command-line-tools/), [dated CLT reports](https://apple.stackexchange.com/questions/418048/how-much-disk-space-do-the-command-line-developer-tools-take-up/418071) |

- **VERIFIED — Published compilation results:** Zig’s **0.15.1** team reported roughly **5×** improvement for its self-hosted x86-64 Debug backend versus LLVM in most of its cases; that compares Zig backend configurations, not languages. A core-team **0.17** incremental demo shows an initial build of about **5 s** for the Fizzy editor and rapid subsequent edits. A separate **2026-11-10 x86-64 Linux web-server benchmark** reports cold build / mean edited rebuild: **C++ 12.10 / 12.16 s; Zig 15.94 / 8.59 s; Rust LTO 23.50 / 5.57 s; Rust with mold and no LTO 18.32 / 0.30 s**. Different libraries, linkers and optimization settings; none is a WebView benchmark. [Zig 0.15.1 measurements](https://ziglang.org/download/0.15.1/release-notes.html), [Zig incremental demo and internals](https://mlugg.co.uk/posts/incremental-compilation-internals/), [benchmark source and methodology](https://github.com/metalagman/albench)
- **UNVERIFIED — Missing evidence:** No matched Tureen-like benchmark establishes a winner for binary size, cold start, aggregate memory, bridge throughput, or five-platform clean/incremental builds. When comparing binaries, hold constant the SDK features, frontend assets, symbols, linkage, and whether installer/loader/engine bytes are included. [Saucer’s example](https://github.com/saucer/saucer) and [Tauri’s benchmark harness](https://tauri-apps.github.io/benchmark_results/) measure different things.

### 4. Scored architecture comparison

**UNVERIFIED — Engineering judgment, not measurements.** 1 = poor fit, 3 = viable with caveats, 5 = strong documented path. A = conventional C++ plus OS-standard toolchains; B = Zig with direct native bindings where possible; C = Zig plus C/ObjC/ObjC++ shims and mobile hosts at a C ABI; D = C++ built with Zig’s driver where qualified; R = Rust with Tauri/Wry. Same intended feature set and system renderer. Footprint scores are for **maintainers**; `3*` is neutral because direct performance evidence is missing. No aggregate score: five-platform delivery and a minimal custom shell are different objectives.

| Criterion | A | B | C | D | R | Evidence behind the judgment |
|---|---:|---:|---:|---:|---:|---|
| Toolchain footprint | 2 | 5 | 3 | 4 | 2 | Small Zig compiler archive; real SDKs remain. [Zig downloads](https://ziglang.org/download/), [Tauri prerequisites](https://v2.tauri.app/start/prerequisites/) |
| Dependency footprint | 4 | 4 | 4 | 4 | 2 | A small bespoke shell can choose a narrower dependency graph than the full framework; no exact byte ratio established. [webview](https://github.com/webview/webview), [Tauri benchmark dependency view](https://tauri-apps.github.io/benchmark_results/) |
| Cache footprint / control | 4 | 3 | 3 | 3 | 2 | C++ object caches can be kept build-local; Zig has explicit cache paths but no automatic GC; Cargo has source GC and separate profile/target outputs. [Zig cache](https://ziglang.org/documentation/master/build.html), [Cargo cache](https://doc.rust-lang.org/cargo/reference/build-cache.html), [Cargo GC](https://doc.rust-lang.org/cargo/reference/config.html#global-caches) |
| Clean compile | 4 | 4 | 4 | 4 | 2 | Small-source-path expectation, not a measured language ordering. Zig’s self-hosted path is not used to compile C++. [Zig 0.17 toolchain](https://ziglang.org/download/0.17.0/release-notes.html), [published timing counterexamples](https://github.com/metalagman/albench) |
| Incremental compile | 4 | 3 | 3 | 4 | 4 | Normal object/crate rebuilds are established; Zig’s deeper incremental path is opt-in and platform-dependent. [CMake/Ninja](https://cmake.org/cmake/help/latest/generator/Ninja.html), [Zig incremental notes](https://ziglang.org/download/0.17.0/release-notes.html), [Cargo profiles](https://doc.rust-lang.org/cargo/reference/profiles.html) |
| Shipped binary size potential | 4 | 4 | 4 | 4 | 3 | Narrow shell favors fewer linked features; not a consequence of language alone. [Saucer](https://github.com/saucer/saucer), [Tauri app size](https://tauri.app/concept/size/) |
| Runtime performance | 3* | 3* | 3* | 3* | 3* | No matched measurements; separate host and renderer costs. [Tauri benchmark methodology](https://tauri-apps.github.io/benchmark_results/) |
| Memory management | 4 | 3 | 3 | 4 | 5 | C++ RAII, Zig explicit allocators, Rust checked ownership; C increases the number of ownership boundaries. [C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines), [Zig memory](https://ziglang.org/documentation/0.17.1/#Memory), [Rust ownership](https://doc.rust-lang.org/book/ch04-00-understanding-ownership.html) |
| Concurrency | 4 | 3 | 3 | 4 | 5 | C++ threads and coroutines, Zig Threaded plus incomplete Evented, Rust async plus mature runtime choices. UI affinity still applies. [C++20 draft](https://isocpp.org/files/papers/N4860.pdf), [Zig I/O](https://ziglang.org/download/0.16.0/release-notes.html), [Tokio shutdown](https://tokio.rs/tokio/topics/shutdown), [WebView2 UI threading](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/threading-model) |
| C/C++ and foreign interop | 5 | 3 | 4 | 4 | 4 | C++ consumes C++ SDKs directly; C bridges isolate ABI/lifetime issues but do not remove them. [Clang ABI](https://clang.llvm.org/docs/MSVCCompatibility.html), [Zig C translation](https://ziglang.org/download/0.17.0/release-notes.html#C-Translation-Moving-to-External-Package), [Rust unsafe/FFI](https://doc.rust-lang.org/book/ch20-01-unsafe-rust.html) |
| Cross-compilation | 3 | 4 | 4 | 4 | 3 | Zig simplifies target code and libc; app SDKs and packaging cap the gain. [Zig platform support](https://ziglang.org/intro/platform-support/), [Tauri prerequisites](https://v2.tauri.app/start/prerequisites/) |
| Memory safety | 2 | 3 | 3 | 2 | 5 | Zig checks classes of illegal behavior; neither Zig nor the Zig C++ driver adds Rust’s lifetime guarantees. Rust score applies chiefly to safe core code. [Zig lifetime and ownership](https://ziglang.org/documentation/0.17.1/#Lifetime-and-Ownership), [Rust unsafe boundaries](https://doc.rust-lang.org/book/ch20-01-unsafe-rust.html) |
| Language/tooling API stability | 5 | 2 | 3 | 4 | 5 | C’s stable public ABI can contain but not remove Zig churn; D keeps C++ source while pinning a pre-1.0 driver. Rust’s stability policy does not freeze Tauri or plugin APIs. [Zig 0.17 changes](https://ziglang.org/download/0.17.0/release-notes.html), [Rust stability commitment](https://blog.rust-lang.org/2015/05/15/Rust-1.0/), [C++ standard draft](https://isocpp.org/files/papers/N4860.pdf) |
| Ecosystem maturity | 5 | 2 | 4 | 4 | 5 | C and C++ reuse vendor SDKs and existing wrappers; Wry already owns five platform backends. [webview](https://github.com/webview/webview), [Saucer](https://github.com/saucer/saucer), [Wry](https://github.com/tauri-apps/wry) |
| Maintenance | 3 | 2 | 3 | 3 | 4 | A/C/D own native glue to varying degrees; B also owns binding coverage and migrations; R inherits upstream maintenance but takes dependency upgrades. [Ghostty build pinning](https://ghostty.org/docs/install/build), [Wry platform implementations](https://github.com/tauri-apps/wry), [Tauri changes](https://github.com/tauri-apps/tauri/releases) |
| OS API integration | 4 | 2 | 4 | 3 | 5 | Desktop C++ precedent is strong; C keeps native host languages; D adds vendor-toolchain qualification; R has the strongest existing desktop/mobile coverage. [webview support](https://github.com/webview/webview#platform-support), [Ghostty native hosts](https://ghostty.org/docs/about), [Wry platform notes](https://github.com/tauri-apps/wry) |

**UNVERIFIED — Decision gate:** Compare **C against R**, with A as a desktop size floor, using the same fixture: create a window, navigate, round-trip a typed message, cancel pending work during close, and reload on a physical device. Record bare runtime and installer bytes, first-paint time, host plus renderer memory, clean/warm/edited build times, and cache growth after adding targets. Qualify Windows ARM64 WebView2, an iOS signed-device build, an Android device build, and the oldest supported Linux WebKitGTK before committing to C. If C does not show a material advantage at the **app-author** boundary, use the existing Rust platform layer and spend the engineering budget on the TypeScript SDK, CLI JSON, MCP, inspector, and live reload. [Wry platform baseline](https://github.com/tauri-apps/wry), [Microsoft WebView2 distribution](https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution), [Apple distribution workflow](https://developer.apple.com/documentation/xcode/creating-a-workflow-that-builds-your-app-for-distribution), [Tauri benchmark controls](https://tauri-apps.github.io/benchmark_results/)
