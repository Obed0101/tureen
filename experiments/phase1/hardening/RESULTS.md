# C++ hardening results — follow-up to E1 and E2 (Linux x64, Windows under Wine)

Status: **Linux done; Windows (MSVC and mingw-w64) built and run under Wine,
not on Windows; macOS not done.** Prototype
numbers for the question "can a hardened C++ runtime stop on the same bugs
as Zig `ReleaseSafe`, and what does it cost?" in
[LANGUAGE_EVALUATION](../../../specs/core/LANGUAGE_EVALUATION.md#phase-1-results-c-c-go-and-zig-2026-12-09).
They are not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, no KVM),
  run 2026-12-09. Script: [run.sh](run.sh). Four full runs; this report
  uses the last one, and the E1 runtime numbers of the first three are in
  [results/earlier/](results/earlier/).
- Compilers ([results/compilers.txt](results/compilers.txt)): GCC 14.2,
  Clang 19.1 with libstdc++ (GCC's library) and with libc++ (LLVM's
  library, also the one Apple ships), mingw-w64 GCC 14 for Windows, Zig
  0.17.1, Rust 1.100.1.
- Hardening flags are the ones the
  [OpenSSF Compiler Options Hardening Guide](https://best.openssf.org/Compiler-Hardening-Guides/Compiler-Options-Hardening-Guide-for-C-and-C++.html)
  recommends, plus undefined-behavior checks in trap mode (no sanitizer
  runtime is shipped):

| Set | Flags |
|---|---|
| GCC, Linux (`gcc-hard`) | `-D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-undefined-trap-on-error -fPIE -pie -Wl,-z,relro,-z,now,-z,noexecstack` |
| Clang + libstdc++ (`clang-hard`, `clang-hard-u`) | The same, with `-fsanitize-trap=all`; `-u` adds `-fsanitize=unsigned-integer-overflow` |
| Clang + libc++ (`libcxx-hard`) | `-stdlib=libc++ -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST` instead of `_GLIBCXX_ASSERTIONS`, the rest as `clang-hard-u` |
| mingw-w64 GCC, Windows | `-D_FORTIFY_SOURCE=2 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong -ftrivial-auto-var-init=zero -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-undefined-trap-on-error -Wl,--dynamicbase,--nxcompat,--high-entropy-va` |

- Every flag was accepted by its compiler with `-Werror`
  ([results/flags.txt](results/flags.txt)).
- Windows with the MSVC ABI is in a
  [separate section](#windows-msvc-abi-under-wine-2026-12-09).
- Three checks:
  1. **Traps:** [traps.cpp](traps.cpp) and [traps.zig](traps.zig) have one
     bug per case. The index or amount comes from the command line, so the
     compiler cannot fold it. Zig is `ReleaseSafe` with the tuned options
     from E1.
  2. **E1:** the C++ prototype from
     [E1 round 2](../e1/RESULTS.md#round-2-c-go-and-a-tuned-zig-build-run-5-2026-12-09)
     built plain (`-std=c++17 -Os -s -fno-exceptions -fno-rtti`) and
     hardened. Size and build time on Linux and Windows. Startup, memory
     and IPC on Linux with E1's [measure.py](../e1/measure.py), 20 runs.
  3. **E2:** the C++ bridge from [E2](../e2/RESULTS.md) built plain and
     hardened. A fresh 5-minute libFuzzer corpus (ASan and UBSan, 903
     files) plus the seeds is replayed through every build and compared
     with Rust. Throughput is measured with [bench.c](bench.c): all inputs
     in a loop for 1.5 s, five times, median. Then 3 minutes of fuzzing
     with the UBSan runtime reporting unsigned wraparound.

## Results

### Which bugs stop the program

| Bug (argument) | GCC plain | GCC hardened | Clang hardened | Clang hardened + unsigned check | Clang + libc++ hardened | Zig `ReleaseSafe` tuned |
|---|---|---|---|---|---|---|
| `std::vector` read past the end (4) | continues | **stops** (assertion message) | **stops** (message) | **stops** (message) | **stops** (trap) | **stops** (panic message) |
| `std::string_view` read past the end (4) | continues | **stops** (message) | **stops** (message) | **stops** (message) | **stops** (trap) | **stops** (message) |
| C array read past the end (4) | continues | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (message) |
| Signed overflow, `INT_MAX - 1 + 5` | continues | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (message) |
| Unsigned wraparound, `UINT_MAX - 1 + 5` | continues | continues | continues | **stops** (trap) | **stops** (trap) | **stops** (message) |
| Shift by 40 | continues | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (trap) | **stops** (message) |
| `memcpy` of 32 bytes into 8 | crashes later (`SIGSEGV`) | **stops** ("buffer overflow detected") | **stops** (same) | **stops** (same) | **stops** (same) | **stops** (message) |

Source: [results/traps.json](results/traps.json). "Continues" means the
program printed a value read from outside the object or a wrapped number
and went on. "Trap" means `SIGILL` with no message. The plain `memcpy`
case had already overwritten the stack when it crashed.

The ELF report ([results/elf.json](results/elf.json)) confirms the
mechanisms in the hardened binaries: `BIND_NOW`, `__stack_chk_fail`,
`__memcpy_chk`, `__glibcxx_assert_fail` and trap instructions. On Windows
([results/pe-check.txt](results/pe-check.txt)), the hardened `.exe` imports
`__stack_chk_fail` and the traps `.exe` also uses `__memcpy_chk` and trap
instructions. The mingw-w64 traps were later run under Wine (see the
[Windows section](#windows-msvc-abi-under-wine-2026-12-09)).

### E1 prototype: cost of hardening

| | Linux plain | Linux hardened | Windows plain | Windows hardened |
|---|---:|---:|---:|---:|
| Binary, bytes | 18,832 | 22,576 | 188,928 | 188,928 |
| xz, bytes | 4,576 | 5,152 (+576) | 70,664 | 70,792 (+128) |
| Build, s | 0.57 | 0.54 | 0.16 | 0.16 |
| Startup median, ms (20 runs) | 187.4 | 185.8 | — | — |
| Process-tree PSS median, MB | 257.2 | 257.3 | — | — |
| IPC round trip p50, µs | 50 | 50 | — | — |

The Windows `.exe` has the same raw size because PE sections are padded to
512 bytes; the content differs, as the xz size shows. Sources:
[results/e1-build.json](results/e1-build.json),
[results/e1-measure-e1-cpp.json](results/e1-measure-e1-cpp.json),
[results/e1-measure-e1-cpp-hard.json](results/e1-measure-e1-cpp-hard.json).

The page timer has a 50 µs step, so the IPC p50 is 50 µs in all runs. The
IPC mean varied from 32 to 71 µs between runs. It was higher for the
hardened build in three of four runs, with overlapping ranges. This is
**no evidence** of a difference either way.

### E2 bridge: behavior and throughput

| Build | Responses different from Rust (915 inputs) | Stopped | ns per call, median |
|---|---:|---:|---:|
| Rust (reference) | — | 0 | 2,892 |
| Zig `ReleaseSafe` | 0 | 0 | 4,478 |
| Zig `ReleaseSafe` tuned | 0 | 0 | 4,495 |
| C++ GCC plain | 0 | 0 | 2,229 |
| C++ GCC hardened | 0 | 0 | 2,214 |
| C++ Clang hardened + unsigned check | 2 | 2 | 2,372 (913 inputs) |
| C++ Clang + libc++ plain | 0 | 0 | 2,820 |
| C++ Clang + libc++ hardened (with the unsigned check) | 0 | 0 | 2,934 |

Source: [results/e2.json](results/e2.json). Absolute times moved by up to
60% between runs on this shared builder; compare rows of one run only.
GCC hardened against GCC plain was within ±2% in all five runs (four full
runs and one short one).

### The unsigned check stops valid inputs with libstdc++

Clang's `-fsanitize=unsigned-integer-overflow` stopped the bridge on two
well-formed requests, such as `{"id":4,"op":"fs.readTextFile","args":{"path":"/"}}`
([results/e2-stops.txt](results/e2-stops.txt)). Three minutes of fuzzing
with the UBSan runtime found 45 inputs, all at one place
([results/e2-unsigned.txt](results/e2-unsigned.txt)): line 495 of
libstdc++'s `basic_string.h`, in `_S_compare`, which computes
`difference_type(__n1 - __n2)` from two string lengths on purpose
([GCC 14.2 source](https://github.com/gcc-mirror/gcc/blob/releases/gcc-14.2.0/libstdc%2B%2B-v3/include/bits/basic_string.h#L495)).
Unsigned wraparound is defined behavior in C++, so this is not a bug, but
it makes the check unusable with libstdc++. The libc++ build had the same
check and did not stop on the 915 inputs; it was not fuzzed on its own.

## Reading the numbers

- **Hardened C++ stops on the same tested bugs as Zig `ReleaseSafe`,
  except unsigned wraparound (VERIFIED for these cases on Linux).** With
  GCC and libstdc++ it stops 6 of 7 cases; with Clang and libc++ in
  hardening "fast" mode, 7 of 7. Without hardening, C++ stopped none of
  them cleanly.
- **The gap is unsigned arithmetic.** Zig checks it by default and makes
  wrapping explicit (`+%`). In C++ it is legal, and the only compiler
  check that catches it also fires inside libstdc++ on valid input. Two
  ways to close it: build with libc++ on every platform (Apple's
  toolchain uses it already; shipping it on Linux and Windows was not
  measured), or a project rule that size arithmetic goes through checked
  helpers such as `__builtin_add_overflow`. A rule is only as good as its
  review and fuzzing.
- **Hardening costs almost nothing here (VERIFIED for these prototypes).**
  +576 bytes xz on Linux, +128 bytes on Windows, the same build time,
  startup and memory, and bridge throughput within ±2%. libc++ was slower
  than libstdc++ for the bridge (about 27%) with or without hardening;
  its hardening added about 4%.
- **The failure report is weaker than Zig's.** Zig prints the panic
  message (for example "index out of bounds: index 4, len 4").
  libstdc++ assertions and `_FORTIFY_SOURCE` print a message. The
  undefined-behavior traps and libc++ "fast" mode stop with `SIGILL` and no
  message, as the
  [libc++ hardening documentation](https://libcxx.llvm.org/Hardening.html)
  describes. A crash reporter or a small message runtime would be needed
  (not tested).
- **Neither language checks lifetimes.** Use after free and dangling
  references are not in the tested cases, and none of these flags claims to
  catch them. RAII in C++ prevents many of them by construction; fuzzing
  with AddressSanitizer in CI (as in E2) is what finds the rest, in either
  language.
- **Zig's bridge was about 2× slower than C++ and 1.5–1.7× slower than Rust**
  in every run, with or without the tuned options. The cause was not
  analyzed (**UNVERIFIED**). All are well under 10 µs per call.

## Windows: MSVC ABI under Wine (2026-12-09)

Script: [msvc.sh](msvc.sh). Same builder class, run 2026-12-09 and
repeated on 2026-12-10 with the WebView2 static loader build added
([results/msvc/](results/msvc/) hold the 2026-12-10 run; trap results did
not change).

### Setup on Windows

- **Toolchain:** Microsoft's own `cl.exe` 19.52 and `link.exe` (MSVC tools
  14.52, Windows SDK 10.0.26100), run under Wine 10.0 through
  [msvc-wine](https://github.com/mstorsjo/msvc-wine).
  [results/msvc/compilers.txt](results/msvc/compilers.txt) lists the
  versions.
- **clang-cl:** Clang 22.1 from [apt.llvm.org](https://apt.llvm.org/), in
  MSVC mode against the same headers and libraries. Debian's Clang 19 is
  refused by this STL, which requires Clang 22 or newer (error STL1000).
- **Static CRT:** every build uses `/MT`, so the binaries contain
  Microsoft's CRT and STL, not Wine's.
- **mingw-w64:** the GCC build from the main run is also run under Wine.
- **Trap programs:** [traps.cpp](traps.cpp) runs under Wine. For this run
  it gained an `fflush` after the "continued" line. Without it, a check
  that fires at function return would discard that line; it does not
  change which check fires.
- **Flags** ([Microsoft compiler options](https://learn.microsoft.com/en-us/cpp/build/reference/gs-buffer-security-check),
  [STL hardening](https://github.com/microsoft/STL/wiki/STL-Hardening)):

| Set | Flags |
|---|---|
| `cl` plain | `/std:c++17 /O2 /MT /EHsc` (`/GS` is on by default) |
| `cl` hardened | plain + `/GS /sdl /guard:cf /D_MSVC_STL_HARDENING=1`; link `/DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /GUARD:CF /CETCOMPAT` |
| `clang-cl` hardened | `cl` hardened without `/sdl`, plus `-ftrivial-auto-var-init=zero -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all`; `-u` adds `-fsanitize=unsigned-integer-overflow` |

All flags were accepted with warnings as errors
([results/msvc/flags.txt](results/msvc/flags.txt)).

### Which bugs stop the program on Windows

| Bug (argument) | `cl` plain | `cl` hardened | `clang-cl` hardened | `clang-cl` hardened + unsigned check | mingw-w64 GCC hardened |
|---|---|---|---|---|---|
| `std::vector` read past the end (4) | continues | **stops** | **stops** | **stops** | **stops** (assertion message) |
| `std::string_view` read past the end (4) | continues | **stops** | **stops** | **stops** | **stops** (message) |
| C array read past the end (4) | continues | continues | **stops** | **stops** | **stops** |
| Signed overflow, `INT_MAX - 1 + 5` | continues | continues | **stops** | **stops** | **stops** |
| Unsigned wraparound, `UINT_MAX - 1 + 5` | continues | continues | continues | **stops** | continues |
| Shift by 40 | continues | continues | **stops** | **stops** | **stops** |
| `memcpy` of 32 bytes into 8 | continues, stops at return | continues, stops at return | continues | continues | **stops** |
| **Stopped before continuing** | 0 of 7 | 2 of 7 | 5 of 7 | 6 of 7 | 6 of 7 |

Source: [results/msvc/traps.json](results/msvc/traps.json).

How to read the outcomes:

- **"Stops"** means the process ended before printing "continued".
- **"Stops at return"** means the program printed the corrupted value, then
  `/GS` found the overwritten stack cookie when `main` returned.
- **Exit codes under Wine:** they are the low byte of the Windows status.
  9 is `0xC0000409`, the status of
  [`__fastfail`](https://learn.microsoft.com/en-us/cpp/intrinsics/fastfail),
  used by `/GS` and the STL checks. 29 is `0xC000001D`, illegal
  instruction (trap). 3 is `abort`.
- **Messages:** none of the MSVC or clang-cl checks print one; the
  mingw-w64 library assertions do.

### E1 prototype with the MSVC ABI

| | `cl` plain | `cl` hardened | `clang-cl` hardened |
|---|---:|---:|---:|
| Binary, bytes | 150,528 | 150,528 | 159,744 |
| xz, bytes | 67,808 | 67,864 (+56) | 69,644 (+1,836) |

Source: [results/msvc/e1-build.json](results/msvc/e1-build.json). Build
times include Wine start-up and are not compared. The app was not run:
Wine has no WebView2 runtime. The PE report
([results/msvc/pe-check.txt](results/msvc/pe-check.txt)) shows the
hardened builds:

- **Image flags:** Control Flow Guard, CET shadow-stack compatibility,
  ASLR with high entropy, and NX.
- **Control Flow Guard tables:** 62 functions in the `cl` build and 84 in
  the `clang-cl` build.

The plain builds have ASLR and NX by default, but no CFG and no CET.

### WebView2 static loader

The E1 Windows platform layer can link Microsoft's
`WebView2LoaderStatic.lib` (x64, WebView2 SDK 1.0.4370.26) instead of
loading `WebView2Loader.dll` at run time (`TUREEN_WV2_STATIC` in
[pal_win.c](../e1/win/pal_win.c)). Built with `clang-cl` hardened, linked
by Microsoft's `link.exe`
([results/msvc/e1-webview2-loader.txt](results/msvc/e1-webview2-loader.txt)):

| Build | Binary, bytes | xz, bytes | Imported DLLs |
|---|---:|---:|---|
| Run-time loader DLL | 159,744 | 69,652 | KERNEL32, SHLWAPI, USER32, ole32 |
| Static loader | 200,704 (+40,960) | 87,024 (+17,372) | ADVAPI32, KERNEL32, SHLWAPI, USER32, ole32 |

- **The static loader links with the MSVC ABI and no Visual Studio
  install** (VERIFIED for linking): the toolchain is the downloaded MSVC
  build tools under Wine plus `clang-cl`. The app then ships one file
  instead of two; it still needs the WebView2 Runtime.
- **Not run:** Wine has no WebView2 runtime, so creating a WebView with the
  static loader is **UNVERIFIED** until a Windows host runs it.
- The static loader costs about 17 KiB xz; the loader DLL it replaces was
  not measured here.

### Reading the Windows numbers

- **The MSVC compiler alone does not reach the Linux result (VERIFIED
  under Wine).**
  - With `/sdl` and STL hardening, `cl` stops the two standard-library
    cases. It has no release-mode check for signed overflow, shifts or
    C arrays.
  - MSVC has no `_FORTIFY_SOURCE`, so the `memcpy` overflow is caught
    only when the function returns, after the corrupted data was used.
  - STL hardening is off by default in the current MSVC release, as its
    documentation says.
- **`clang-cl` with the MSVC STL comes close.** It stops 5 of 7 cases, or
  6 of 7 with the unsigned check. Whether the unsigned check fires on
  valid input inside the MSVC STL, as it does in libstdc++, was not tested.
  [Microsoft supports clang-cl](https://learn.microsoft.com/en-us/cpp/build/clang-support-msbuild)
  in Visual Studio and MSBuild.
- **No Windows build stopped the `memcpy` overflow before it happened.**
  The `/GS` cookie in the `clang-cl` build did not catch it at all; the
  cause was not analyzed (**UNVERIFIED**). Copies into fixed-size buffers
  need bounds-checked helpers on Windows, not a compiler flag.
- **The cost is small.** Hardening adds 56 bytes xz with `cl` (184 in the
  2026-12-09 run) and 1.8 KB with `clang-cl`. Speed was not measured on
  Windows.

## Limits

- Windows: run under Wine, not on Windows. Wine runs the same machine
  code, but how Windows reports a stop (Windows Error Reporting, crash
  dumps) and CET enforcement, which needs hardware and OS support, were
  not tested (**UNVERIFIED**). E1 runtime and E2 bridge numbers were not
  measured on Windows.
- macOS: not done. The libc++ results come from LLVM's libc++ 19 on Linux,
  not from Apple's toolchain (**UNVERIFIED** for Apple clang).
- The trap cases are small and chosen by hand. They show that each check
  works, not how many real bugs it would catch.
- The IPC timer resolution (50 µs) is too coarse to see small differences.
- One builder, one compiler version per family.

## Earlier runs

- Three short runs (20 s fuzzing, 2 runs per binary) found script errors:
  Zig 0.17 removed the `**` array repetition operator (now `@splat`), and
  the throughput step stopped on the build with the unsigned check. The
  third short run completed.
- Run 1 had no input that tripped the unsigned check. Run 2 found it, and
  the script stopped on the expected non-zero exit of the diagnosis step.
  Run 3 added the libc++ plain baseline and ended with a broken pipe in
  the summary step. Run 4 is this report.
