# 0018. Layered memory safety for the C++ runtime

- Status: **Proposed**. Needs a maintainer review focused on security
  before it is accepted ([AGENTS](../../AGENTS.md#security-sensitive-areas)).
- Date: 2026-12-18
- Normative details: [CPP_SAFETY_PROFILE](../security/CPP_SAFETY_PROFILE.md)
- Owning phase: [Phase 9](../IMPLEMENTATION_PLAN.md#phase-9--hardening-and-supply-chain)
  (implemented on Linux, acceptance open). No new phase is needed.

## Context

[ADR 0004](0004-runtime-language.md) chose hardened C++ and accepted that
use after free and data races stay a residual risk
([SECURITY_MODEL](../security/SECURITY_MODEL.md#memory-safety)). This ADR does
not reopen that choice. It decides how to reduce the residual risk with
tools that fit a small C++ code base.

An audit of the repository at commit `099b271` found these facts
(**VERIFIED** by reading the files):

- **The code applies less than the specs promise.** ADR 0004 and the
  security model promise automatic variable initialization and trapping
  checks for signed overflow, bounds and shifts in every build.
  [`runtime/CMakeLists.txt`](../../runtime/CMakeLists.txt) applies them
  only for `clang-cl` on Windows. The Linux release build uses GCC and has
  neither. `_GLIBCXX_ASSERTIONS` is set by compiler ID, so Clang with
  libstdc++ and mingw skip it. `_FORTIFY_SOURCE=3` is skipped when no build
  type is set.
- **The iOS build bypasses CMake.** `runtime/ci/ios-build.sh` compiles with
  `-O2` and the stack protector only. It has no warnings, no FORTIFY, no
  libc++ hardening, no auto-var-init and no trapping checks.
- **Several promised or useful controls do not exist:** libc++ hardening
  mode, `-Wunsafe-buffer-usage`, `-Wthread-safety`, `lifetimebound`, Android
  `memtagMode`, ThreadSanitizer, clang-tidy and warnings as errors. The
  security model promises ThreadSanitizer and static analysis.
- **Size.** First-party native code under `runtime/src` and
  `runtime/include` is about 15,000 lines. That is above the "well under
  10k" target for core and bridge in
  [REQUIREMENTS](../product/REQUIREMENTS.md) (NF-1). Core, bridge and headers
  alone are about 4,600 lines.
- **Where the risk is.** Not the parsers: they use `std::string` and
  `std::string_view`, have no `strcpy` family calls, and are fuzzed. The
  risk is manual lifetime handling in the platform layers (PALs): `void *`
  callback contexts, raw `new` objects whose ownership depends on one of
  several GLib callbacks firing, `GWLP_USERDATA` cast to a window pointer,
  detached threads that hold a raw `Runtime *`, and about 140 raw pointer
  members. There are no thread-safety or lifetime annotations.

Rust's complaints and real guarantees were also reviewed so that this
design does not copy Rust's costs and does not claim Rust's guarantees.

## Options considered

Each option is a candidate for one layer. Sources for costs and platform
support are in [RESEARCH_SOURCES](../research/RESEARCH_SOURCES.md#c-memory-safety-and-hardening).

| Option | Bug classes | Cost | Verdict |
|---|---|---|---|
| Apply the promised flags everywhere | Uninitialized reads, overflow, bounds | Flags; small run-time cost | Adopt (Layer 0) |
| Standard-library hardening (libc++, libstdc++, MSVC STL) | Container and iterator misuse | 0.30% fleet average at Google (**REPORTED**: search result of the Google post) | Adopt (Layer 0) |
| `-Wunsafe-buffer-usage` with `std::span` | Spatial, static | No run-time cost; source churn | Adopt (Layer 1) |
| `lifetimebound`, `-Wdangling`, `-Wlifetime-safety` | Temporal, partial, static | No run-time cost | Adopt (Layer 1) |
| `-Wthread-safety` with annotated mutexes | Races on mutex-guarded data | No run-time cost (**VERIFIED**) | Adopt (Layer 1) |
| Small first-party helpers | Callback lifetime, spans, locks | Code to write and review | Adopt (Layer 2) |
| ThreadSanitizer, Android MTE, GWP-ASan | Races, spatial, temporal | CI time; MTE and GWP-ASan need hardware or allocator support | Adopt (Layer 3) |
| Fil-C in a test-only CI job | Spatial, temporal, type confusion | CI time; Linux only | Research only (Layer 3) |
| Vendor PartitionAlloc and `raw_ptr` (BackupRefPtr) | Temporal (exploit mitigation) | Large dependency; replaces the allocator | Rejected |
| Fil-C as the production toolchain | Spatial, temporal | Own libc and runtime; Linux only | Rejected |
| Circle or Safe C++ | Designed for borrow checking | Not open source (**REPORTED**); proposal dropped (**REPORTED**) | Rejected |
| cppfront | Default checks | New syntax; license **UNVERIFIED** | Rejected |
| Carbon | Planned | Experimental; not a layer on C++ | Rejected |
| Apple `-fbounds-safety` | Spatial, C only | Apple fork; not upstream (**VERIFIED**) | Rejected for now |
| Clang CFI | Control-flow hijack, bad casts | Needs LTO and static linking | Not now; re-check |

## Decision

Adopt four layers, ordered by value divided by cost. Each layer is
independent and ships in stages (see the
[rollout](../security/CPP_SAFETY_PROFILE.md#staged-rollout)).

### Layer 0: close the gap between promise and code

Apply the hardening that ADR 0004 and the security model already promise,
in every build, each flag gated on compiler support:

- `-ftrivial-auto-var-init=zero` for every Clang and for GCC where
  supported.
- The trapping UBSan subset
  (`-fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all`
  or the compiler's spelling) wherever it is supported.
- Standard-library hardening chosen by the standard library in use, not by
  the compiler ID: `_LIBCPP_HARDENING_MODE_FAST` for libc++ (macOS, iOS,
  Android), `_GLIBCXX_ASSERTIONS` for libstdc++, `_MSVC_STL_HARDENING=1` for
  the MSVC STL.
- `_FORTIFY_SOURCE=3` also when the build type is unset, where the platform
  honours it.
- Candidates from the OpenSSF guide: `-fstack-clash-protection`,
  `-fcf-protection=full` on x86-64, `-mbranch-protection=standard` on
  arm64. The Phase 1 experiment tested the first two on Linux.
- Parity for iOS: the iOS build uses the same flag set as the CMake build.
- Every flag has a verifier in CI (a binary check or a compile-command
  check), so the security model can say what is applied.

### Layer 1: an enforced safe subset

For first-party code, compiled with Clang in a dedicated CI job:

- `-Wunsafe-buffer-usage` with `std::span` in place of pointer plus length.
- `[[clang::lifetimebound]]` on functions that return views or references
  into their arguments, with `-Wdangling` and, where the minimum Clang
  supports it, `-Wlifetime-safety-permissive`.
- `-Wthread-safety` with annotated mutex wrappers and `GUARDED_BY` on every
  shared field.
- A clang-tidy profile (`bugprone-*`, `cppcoreguidelines-owning-memory`,
  `cppcoreguidelines-pro-bounds-*`, and a ban on `reinterpret_cast`, C
  arrays and raw `new` and `delete` outside marked regions).
- An explicit, reviewed escape hatch for unsafe regions, similar in spirit
  to Rust's `unsafe` block: a macro pair that suppresses the warnings
  locally, must carry a `SAFETY:` comment, and needs `CODEOWNERS` review.
  The marker makes unsafe code searchable and countable. It does not make
  it safe.

### Layer 2: small first-party helpers

Header-only, written by the project, not copied from another project
(licensing stays simple; no dependency):

- Checked span and index helpers.
- A typed context handle for C callbacks that replaces `void *ctx`. A
  generation-checked handle lets a callback for a destroyed window fail
  safely.
- Owner and borrow pointer wrappers with dangling checks in debug builds.
- An annotated `Mutex`, a scoped lock and `Guarded<T>`, plus a main-thread
  capability that turns "main thread only" into a compile-time check.

Use `std::span`, `std::string_view` and `std::optional` first. Add a helper
only where the standard library has no answer.

### Layer 3: runtime detection

- Keep ASan, UBSan and libFuzzer in CI.
- Add a ThreadSanitizer job on Linux.
- Opt into Android MTE (`android:memtagMode`, async first) after a test on
  a device that supports it. Android's default allocator is Scudo with
  GWP-ASan.
- Optional research job: run the unit tests under Fil-C on Linux. Test
  only; never shipped.

### Rejected, with reasons

- **Vendoring PartitionAlloc and BackupRefPtr.** It is a large dependency
  that replaces the allocator and wraps every pointer member. It is an
  exploit mitigation, not a prevention. Google reports per-allocation
  overhead of 4 bytes in later revisions (**REPORTED**). It does not fit a
  runtime of this size. The Layer 2 borrow wrapper has a smaller goal.
- **Fil-C as the production toolchain.** It is a compiler fork with its own
  libc and runtime. Its page lists Linux only and gives no overhead figures
  (**VERIFIED** for what the page says). It cannot serve five platforms.
- **Circle and Safe C++.** The Safe C++ proposal was dropped (**REPORTED**),
  and Circle is a single-vendor compiler whose license is not open source
  (**REPORTED**). It would also be a new language for contributors.
- **cppfront.** It needs a rewrite in a different syntax, and its license
  was not confirmed (**UNVERIFIED**). Its useful ideas moved into C++26
  (hardening, erroneous behavior).
- **Carbon.** It is an experimental successor language, not a safety layer
  for C++.
- **`-fbounds-safety`.** Upstreaming is in progress and it is not available
  to users of a stock toolchain (**VERIFIED**). It is a C extension.
  Re-check when upstream ships it.

## What this does not give

Compared with Rust, this design gives no compile-time proof of absence of
use after free, and no compile-time proof of data-race freedom. Clang's
lifetime analysis is for bug finding, not verification, so it can miss bugs
and report false ones (**VERIFIED**). Thread-safety analysis covers only
data guarded by an annotated mutex. It does not see atomics, lock-free
code, pointers that escape a thread or unannotated data (**VERIFIED**).
Profiles that might give stronger guarantees are not shipped in any
compiler and are planned for C++29 at the earliest (**REPORTED**).

The honest statement is "reduces risk", never "prevents". The security
model keeps its residual-risk sentence. No document may claim that Tureen
is safer than another project without an audit or a report produced under
[BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md).

Rust's own limits also apply to any comparison. Safe Rust gives no
guarantee on deadlocks, leaks, logic bugs or the FFI boundary
(**VERIFIED**: [Rust Reference](https://doc.rust-lang.org/reference/behavior-not-considered-unsafe.html)).
Android reports a roughly 1000 times lower memory-safety vulnerability
density for Rust code, from a small sample (**VERIFIED** as a report, with
that caveat). There is no equivalent measurement for hardened C++, so any
such claim for this design is **UNVERIFIED**.

## Rust complaints this design avoids

- No new language and no borrow-checker learning curve. Contributors keep
  writing C++.
- Incremental adoption. Flags, warnings and helpers apply file by file.
  Android attributes much of its gain to new code, while old code ages
  (**REPORTED**).
- No FFI cost. The runtime already crosses into C and OS APIs, and Rust's
  interop tooling for C++ has rough edges (**REPORTED**).
- No crate supply chain. The helpers are in-tree and the project adds no
  dependency.

It makes no claim about compile times. C++ builds are slow too, and there
is no comparison data (**no evidence**). Any compile-time claim needs a
benchmark under [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md).

## Consequences

- Release binaries change (new flags, hardened library checks, trapping
  checks). Trap-mode checks stop the process without a message, so the
  crash handler requirement in ADR 0004 gets more weight. These changes
  should land before the external audit, so the audit covers what ships.
- **Run-time cost.** Published figures: libc++ hardening 0.30% fleet
  average at Google (**REPORTED**); `_FORTIFY_SOURCE` 0.1% and
  `-ftrivial-auto-var-init=zero` about 0.7% in one server benchmark
  (**REPORTED**, OpenSSF guide and an LLVM discussion). None of these is a
  Tureen measurement. Tureen's startup, memory and size must be measured
  under the benchmark methodology before and after Layer 0
  (**UNVERIFIED** until then).
- **Source churn.** Layer 1 touches pointer-plus-length code, callback
  contexts and mutexes across about 15,000 lines. The size of the work is
  not measured (**UNVERIFIED**). Stage 1 runs in report-only mode to
  measure it before anything fails the build.
- **Helpers are new code to review.** They add to the first-party line
  count that NF-1 limits. They are justified only if they remove more risk
  than they add. Keep them small.
- **Toolchain coverage differs.** The Linux release build uses GCC, which
  ignores the Clang-only annotations. Layer 1 therefore runs in a Clang job
  and is not a property of the shipped GCC binary. MSVC `cl` cannot run it.
- **Platforms without hardware.** Windows, macOS, Android and iOS results
  stay **UNVERIFIED** until run on those hosts or devices, as in
  [runtime results](../../runtime/RESULTS.md).
- **Specs change.** [SECURITY_MODEL](../security/SECURITY_MODEL.md#memory-safety)
  gets a status note now. When this ADR is accepted and Layer 0 lands, its
  mitigation list is updated to say which claim has which verifier.
- This ADR supersedes no part of ADR 0004. It adds the means to meet it.
- The repository has two ADRs numbered 0011. Renumbering is out of scope.

## Open question for maintainers

The Layer 1 and Layer 2 profile could be offered as an opt-in CMake module
or preset to other C++ projects. Non-app C++ projects are not a persona in
[PRODUCT](../product/PRODUCT.md). Native plugin authors are the only C++
audience, and plugins are optional and not enabled
([ADR 0011](0011-plugin-c-abi-v1.md)). Offering the profile to them or to
other projects is a new product direction. It needs a separate product
decision and a PRODUCT change. **This ADR does not decide it.** A checked
C++ wrapper over `plugin.h` for plugin authors is a possible smaller step,
and it also needs a decision.

## Acceptance gates

This ADR moves to **Accepted** when a security-focused maintainer has
reviewed it. The work is done when the
[profile's acceptance gates](../security/CPP_SAFETY_PROFILE.md#acceptance-gates)
pass.
