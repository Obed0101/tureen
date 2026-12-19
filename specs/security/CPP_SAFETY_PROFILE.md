# C++ safety profile

Status: **Proposed**, pending [ADR 0018](../decisions/0018-layered-cpp-memory-safety.md).
This document is normative once the ADR is accepted. It changes security
rules, so it needs a maintainer review focused on security
([AGENTS](../../AGENTS.md#security-sensitive-areas)).

The profile applies to first-party native code: `runtime/src`,
`runtime/include` and, later, `cli/`. It does not apply to generated code,
vendored dependencies or tests that deliberately break the rules.

It reduces risk. It does not prove the absence of use after free or data
races ([limits](#what-the-profile-does-not-give)).

## Evidence of the current state

Current values below were read from the repository at commit `099b271`
(**VERIFIED** by reading the files; no build was run). Required values are
the target of this profile. Results on Windows, macOS, Android and iOS
stay **UNVERIFIED** until run on those hosts or devices
([runtime results](../../runtime/RESULTS.md)).

## Layer 0: build flags per platform

Each required flag is applied only when the compiler accepts it (a CMake
`check_cxx_compiler_flag` test or equivalent), and each has a verifier.
A flag that a compiler does not support is listed as "not available", not
silently skipped.

Legend: **Y** applied, **N** not applied, **n/a** not applicable to the
platform. "Now / required" shows the current state, then the target.

| Protection | Linux GCC (release) | Linux Clang | Windows clang-cl | Windows MSVC `cl` | Windows mingw | macOS | Android | iOS |
|---|---|---|---|---|---|---|---|---|
| Stack protector | Y / Y | Y / Y | `/GS` Y / Y | `/GS` Y / Y | Y / Y | Y / Y | Y / Y | Y / Y |
| Library hardening | `_GLIBCXX_ASSERTIONS` Y / Y | libstdc++: N / Y; libc++: N / `_LIBCPP_HARDENING_MODE_FAST` | `_MSVC_STL_HARDENING` Y / Y | Y / Y | N / Y | N / `_LIBCPP_HARDENING_MODE_FAST` | N / `_LIBCPP_HARDENING_MODE_FAST` | N / `_LIBCPP_HARDENING_MODE_FAST` |
| `_FORTIFY_SOURCE=3` | Y (Release) / Y (also unset build type) | Y (Release) / Y | n/a | n/a | Y (Release) / Y | Y (Release, SDK permitting) / Y | Y (Release) / Y | N / Y if the SDK honours it |
| `-ftrivial-auto-var-init=zero` | N / Y if supported | N / Y | Y / Y | N / n/a (`/sdl`) | N / Y if supported | N / Y | N / Y | N / Y |
| Trapping UBSan subset | N / Y if supported | N / Y | Y / Y | N / n/a | N / Y if supported | N / Y | N / Y | N / Y |
| Stack clash protection | N / Y | N / Y | n/a | n/a | n/a | N / Y if supported | N / Y | N / Y if supported |
| CET or branch protection | OS default / `-fcf-protection=full` (x86-64) | same | `/CETCOMPAT` Y / Y | Y / Y | N / n/a | OS default / `-mbranch-protection=standard` (arm64) | N / `-mbranch-protection=standard` (arm64) | N / `-mbranch-protection=standard` |
| Control Flow Guard | n/a | n/a | Y / Y | Y / Y | N / n/a | n/a | n/a | n/a |
| RELRO, NX, PIE | Y (PIE **UNVERIFIED**) / Y | same | n/a | n/a | n/a | OS | Y / Y | OS |
| Android `memtagMode` | n/a | n/a | n/a | n/a | n/a | n/a | N / async after a device test | n/a |
| Warning level | `-Wall -Wextra` | same | `/W4` | `/W4` | `-Wall -Wextra` | `-Wall -Wextra` | `-Wall -Wextra` | none / `-Wall -Wextra` |

Notes:

- The iOS build (`runtime/ci/ios-build.sh`) bypasses CMake. It must take the
  same flag list as the CMake build. One source of truth is required, for
  example a CMake module that exposes the list and a way for the script to
  read it. Do not copy flag lists by hand.
- Library hardening is chosen by the standard library in use, not by the
  compiler ID. Today `_GLIBCXX_ASSERTIONS` is set only for the GNU compiler
  ID outside Windows.
- libc++ hardening macros must be set before any header is included, by the
  build system and not in a header. The Android NDK and Xcode defaults for
  the hardening mode are **UNVERIFIED**; read `_LIBCPP_HARDENING_MODE_DEFAULT`
  in the installed `__config_site`.
- Auto-var-init and the trapping subset must be re-measured for size and
  startup under
  [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md) before any claim.
- Trapping checks stop the process without a message. Keep the crash
  handler described in [ADR 0004](../decisions/0004-runtime-language.md).
- Sanitized and fuzz builds keep their own flags. Do not combine the
  trapping subset with `-fsanitize=undefined` in the same build in a way
  that hides sanitizer reports.

Verifiers (each required flag needs one):

- Compile-command check: a CI step that reads `compile_commands.json` and
  fails if a required flag is absent for a first-party target.
- Binary check: the `pe_flags` style check for PE files, and an equivalent
  `readelf` or `llvm-readobj` check for RELRO, PIE, NX and stack protector
  on ELF.
- Manifest check: the Android manifest contains the chosen `memtagMode`.

## Layer 1: the safe subset

Rules for first-party code. Each rule is enforced by a Clang warning or a
clang-tidy check. Enforcement runs in a Clang CI job over every source that
compiles on the host: Linux sources on Linux, Windows sources through the
`clang-cl` cross build, Apple sources on a macOS job. The shipped Linux
release binary is built with GCC, so these rules are not a property of that
binary.

| Rule | Mechanism |
|---|---|
| No pointer arithmetic or indexing on raw pointers; no `span(ptr, n)` from untrusted sizes; no unchecked `memcpy` family | `-Wunsafe-buffer-usage` |
| Pass buffers as `std::span` or `std::string_view`, never as pointer plus length, inside the runtime | `-Wunsafe-buffer-usage`, review |
| Functions that return a view or reference into an argument or member are marked `[[clang::lifetimebound]]` | `-Wdangling`, `-Wreturn-stack-address`, `-Wlifetime-safety-permissive` where the minimum Clang supports it |
| Every field shared between threads is `GUARDED_BY` a mutex or is a documented atomic | `-Wthread-safety` |
| No raw `new` or `delete`, no `malloc` or `free`, outside marked regions | clang-tidy `cppcoreguidelines-owning-memory` |
| No `reinterpret_cast`, `const_cast`, C-style casts or C arrays outside marked regions | clang-tidy |
| No `void *` outside the C ABI headers and marked regions | clang-tidy or a repository script |
| No `std::thread::detach` that captures a raw pointer or reference | review and clang-tidy |
| Lambdas that capture by reference or `this` are not stored or posted to another thread | review |

Clang version support for `-Wunsafe-buffer-usage`, `lifetimebound` and
`-Wlifetime-safety` is **UNVERIFIED**. Gate each flag by a compile check and
record the minimum Clang version in the CI job. `-Wlifetime-safety` is
intra-procedural and for bug finding only (**VERIFIED**:
[Clang docs](https://clang.llvm.org/docs/LifetimeSafety.html)).

### The unsafe marker

Code that must break a rule sits inside a marked region. The marker is a
macro pair defined in one internal header:

```cpp
// SAFETY: <why every operation in the region is sound, and which
// invariant the caller must keep.>
TUREEN_UNSAFE_BEGIN("short reason");
...
TUREEN_UNSAFE_END();
```

The macros expand to the Clang `#pragma clang unsafe_buffer_usage` pair and
to clang-tidy suppressions for the same region (an exact spelling is a
design detail). On other compilers they expand to nothing.

Rules:

1. Every region has a `SAFETY:` comment directly above `TUREEN_UNSAFE_BEGIN`.
   A repository script fails the build if a marker has none, if a `BEGIN`
   has no `END`, or if a suppression appears without the marker.
2. Regions are small: one function or less, not a file. Whole-file regions
   are not allowed.
3. A change that adds, moves or widens a marker needs approval from a
   maintainer listed in `CODEOWNERS` for the path. The repository
   `CODEOWNERS` currently assigns every path to the maintainers team.
   Stage 1 adds a rule that sends the marker header and the marker budget
   file to the security-focused reviewers.
4. A budget file lists the number of regions per source file. The count may
   go down freely. It may go up only in a pull request that explains why,
   and that a code owner approves.
5. Regions at the C ABI and OS boundary (callbacks, COM, JNI, Win32
   messages) are expected. Regions in parsers need a fuzz target that
   covers them.
6. The marker is a review tool. It does not make the code inside safe.

## Layer 2: helpers

Header-only, in-tree, written by the project, in an internal directory (not
in the public `runtime/include/tureen` ABI headers). Design level only;
names are provisional. Each helper needs unit tests and, where it parses
external data, a fuzz target.

- **Checked span and index helpers.** `at(span, i)` and `subspan` that trap
  on error in every build, `checked_add` and `checked_mul` for size
  arithmetic on external input, and a copy helper that takes two spans and
  checks sizes. These replace the checked helpers that the security model
  already promises for copies into fixed-size buffers.
- **Typed callback context handle.** A `Handle<T>` is a pair of an index and
  a generation. A `HandleTable<T>` owns the objects. C callbacks carry the
  handle value (as an integer or a `void *` that is only a number) and never
  a pointer. On entry, the callback calls `resolve()`. If the object was
  destroyed, the generation no longer matches, `resolve()` returns an empty
  result and the callback returns. Resolve runs on the owning thread, which
  matches the rule that UI objects stay on the main thread. The single cast
  between handle and `void *` lives in one marked region.
- **Owner and borrow wrappers.** `Owned<T>` is a `std::unique_ptr` with a
  stated deleter (for example, a GLib or COM release). `Borrow<T>` is a
  non-owning pointer that cannot be null by construction. In debug and
  sanitizer builds a `Borrow<T>` also holds a weak token from its `Owned<T>`
  and checks it on dereference. In release builds it is a plain pointer. Its
  cost is **UNVERIFIED** until measured.
- **Annotated synchronization.** A thin annotation header (`GUARDED_BY`,
  `REQUIRES`, `ACQUIRE`, `RELEASE`, `EXCLUDES`, `CAPABILITY`,
  `SCOPED_CAPABILITY`, as on the Clang documentation page), a `Mutex`, a
  scoped lock, and `Guarded<T>` whose value is reachable only through a
  lock. A `MainThread` capability marks functions and data that must run on
  the main thread, so `REQUIRES(main_thread)` checks the rule that today is
  enforced by `on_main_thread()` at run time. Libc++ annotations for
  `std::mutex` are **UNVERIFIED**, so wrap the mutex.

Helpers must stay small. If a helper grows past a few hundred lines or needs
a template-heavy design, stop and review the design instead.

## Layer 3: runtime detection

| Tool | Scope | Status now | Required |
|---|---|---|---|
| ASan and UBSan with libFuzzer | Linux, per pull request and nightly | Y | keep |
| ASan and UBSan on the unit tests | Linux | Y | keep |
| ASan and UBSan on macOS | macOS unit tests | N | add when a macOS runner can run them |
| ThreadSanitizer | Linux unit tests and app self-tests | N | add (report mode first) |
| Android MTE | Android arm64 with MTE hardware | N | async mode after a device test (**UNVERIFIED**) |
| GWP-ASan | Android (Scudo default) | OS default (**UNVERIFIED**) | no change; document |
| Fil-C test job | Linux unit tests | N | optional research job, test only |

ThreadSanitizer cannot run in the same build as ASan. It needs its own job
and option. MTE finds overflow and use after free on supported hardware, but
not an overflow inside a 16-byte granule (**VERIFIED**:
[Android docs](https://source.android.com/docs/security/test/memory-safety/arm-mte)).

## What the profile does not give

- No compile-time proof of absence of use after free. Lifetime analysis can
  miss bugs and report false ones.
- No compile-time proof of data-race freedom. Thread-safety analysis covers
  mutex-guarded data only. Atomics, lock-free code and escaping pointers are
  outside it. ThreadSanitizer sees only what the tests execute.
- Code outside marked regions can still be wrong in ways the tools do not
  see. Code inside them is trusted by review only.
- Safe Rust does not guarantee absence of deadlocks, leaks or logic errors
  either. A comparison with Rust must say which guarantee it means.
- No measurement shows how many bugs this profile prevents in Tureen
  (**no evidence**). The false-negative rate of the chosen analyzers on
  known use-after-free and race bugs is **UNVERIFIED**; measure it on a
  small corpus before relying on the analyzers.

## Staged rollout

### Stage 1: flags, report-only warnings, helpers, CI jobs

- Layer 0 flags, gated on compiler support, with verifiers. iOS parity.
- Layer 1 warnings and the clang-tidy profile in a CI job that reports and
  does not fail. The job publishes warning counts per directory.
- The marker header, the check script and the budget file.
- The Layer 2 helpers with unit tests, not yet used outside tests.
- A ThreadSanitizer job and the analysis job, both in report mode.
- Before and after measurements of Layer 0 under the benchmark methodology.

Status: all items except the measurements are in the tree. None has run in
CI, so each is **UNVERIFIED**; the measurements are **not implemented**
([runtime results](../../runtime/RESULTS.md#c-safety-profile-stage-1)).

### Stage 2: migrate the hotspots

Move the riskiest code to the helpers, in this order (from the audit):

1. GTK window ownership and signal-handler contexts
   (`runtime/src/pal/linux/pal_gtk.cpp`).
2. Win32 window pointer in `GWLP_USERDATA` and `PostMessageW` payloads
   (`runtime/src/pal/windows/pal_win.cpp`).
3. The detached HTTP worker and the global job map
   (`runtime/src/pal/windows/pal_win_modules.cpp`).
4. Raw `new` of dialogs, clipboard and popup state
   (`runtime/src/pal/linux/pal_gtk_modules.cpp`).
5. Detached threads that hold a raw `Runtime *`
   (`runtime/src/modules/process_module.cpp`,
   `runtime/src/modules/fs_modules.cpp`).
6. `Responder` and its lifetime check in `runtime/src/core/runtime.cpp`.
7. The remaining hotspots: `runtime/src/modules/update_slots.h`, the
   clipboard and offset code in `pal_win_modules.cpp`, and the JNI and
   `void *` code in `runtime/src/modules/desktop_modules.cpp` and
   `runtime/src/pal/android/host.cpp`.

Each migration is its own pull request with tests, including a test that a
stale handle is rejected.

### Stage 3: enforce

- Warnings become errors for first-party code (`-Werror`, `/WX`), starting
  with `runtime/src/core` and `runtime/src/modules`, then the PALs.
  The current baseline is zero warnings on Linux release
  ([results](../../runtime/RESULTS.md)).
- The ThreadSanitizer and analysis jobs become required checks.
- The security model's mitigation list names a verifier for each claim.

## Acceptance gates

Layer 0:

- Every flag in the flag table has a verifier, and the verifier passes in
  CI on Linux. Windows, macOS, Android and iOS verifiers pass on those
  hosts or the claim stays **UNVERIFIED**.
- The iOS build and the CMake build read one flag list.
- Unit tests and fuzz targets pass with the new flags.
- A benchmark report under the benchmark methodology shows startup, memory
  and size before and after. No claim about cost is made without it.

Layer 1 and 2:

- The Clang job runs on the first-party sources of each platform that CI
  can build.
- Stage 3: zero warnings from the Layer 1 set outside marked regions in
  first-party code.
- The marker check passes, and the marker budget has not grown without
  review.
- Hotspots 1 to 4 from the audit no longer use `void *` contexts or raw
  `new` outside marked regions, and each has a test for a stale handle.
- `GUARDED_BY` covers every field in the shared-state table of the audit.

Layer 3:

- The ThreadSanitizer job is green on Linux for unit tests and app
  self-tests, with any suppression listed and explained.
- MTE: a test on an MTE-capable Android device before the manifest change
  ships. Until then it is **not implemented** and **UNVERIFIED**.

Overall:

- A security-focused maintainer reviews this profile, the marker rules and
  the flag changes.
- The changes land before the external audit in
  [Phase 9](../IMPLEMENTATION_PLAN.md#phase-9--hardening-and-supply-chain),
  so the audit covers the shipped configuration.
- First-party line count is reported before and after, because helpers add
  code and the target NF-1 limits it.

## Out of scope

Offering this profile to non-app C++ projects as an opt-in CMake module or
preset is a product decision. It is not decided here. See the open question
in [ADR 0018](../decisions/0018-layered-cpp-memory-safety.md#open-question-for-maintainers).
