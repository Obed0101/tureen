# E8 results — Android host skeleton (built on Linux x64)

Status: **Android build done; not run on Android.** The builder has no KVM,
so the Android emulator could not use VM acceleration, and it was not run. The iOS half of E8 needs macOS and is not
done. These are prototype numbers for the "effort and glue size" question in
[LANGUAGE_EVALUATION](../../../specs/core/LANGUAGE_EVALUATION.md#experiments-phase-1).
They are not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, no KVM),
  run 2026-12-09. Script: [run.sh](run.sh).
- Toolchains: Zig 0.17.1, Rust 1.100.1, Android NDK 27.3.13750724 (clang 18), Gradle 8.11.1, Android Gradle Plugin 8.7.3, Kotlin 2.1.0,
  OpenJDK 21, `androidx.webkit` 1.12.1. Targets: `arm64-v8a` and `x86_64`,
  `minSdk` 26 ([TARGET_MATRIX](../../../specs/product/TARGET_MATRIX.md)),
  `compileSdk` and `targetSdk` 35.
- One Kotlin host ([android/](android/)) for both candidates. It does three
  things:
  - creates an `Activity` with one `WebView`;
  - serves the page from `https://appassets.androidplatform.net/` through
    `shouldInterceptRequest`, with the bytes returned by the native core;
  - passes calls from `WebViewCompat.addWebMessageListener` to the native
    core and replies through `JavaScriptReplyProxy`. This is the channel
    planned in [IPC](../../../specs/core/IPC.md).
- Two native cores with the same behavior and the same two JNI functions,
  `call(String): String?` and `asset(String): ByteArray?`:
  - candidate C: [core/zig/core.zig](core/zig/core.zig). It uses the raw
    JNI function table by index; [jni_check.c](jni_check.c) checks the
    indices against the NDK and JDK `jni.h`.
  - candidate R: [core/rust/src/lib.rs](core/rust/src/lib.rs), with the
    `jni` crate 0.21.1 and the E1 release profile.
- One flavor per core (`zig`, `rust`). R8 shrinking is on. Each APK is
  signed with a throwaway debug key made on the builder.
- **16 KiB pages:** every library is linked with
  `-z max-page-size=16384 -z common-page-size=16384`. The script checks
  that every `LOAD` segment is aligned to at least 16 KiB and that
  `GNU_RELRO` ends safely, as the
  [Android page-size guide](https://developer.android.com/guide/practices/page-sizes)
  requires.
- **JNI check without Android:** the same cores are built for desktop Linux
  and loaded by a desktop JVM ([jvm/](jvm/)), which runs functional checks,
  call timing and 4 threads × 50,000 calls. This exercises the JNI glue on
  HotSpot, not on Android's runtime (ART).
- Zig is built three ways: `ReleaseSafe` (as in E4), `ReleaseSmall`, and
  `ReleaseSafeTuned`. The tuned build is `ReleaseSafe` with
  [../e1/zig/src/tuned.zig](../e1/zig/src/tuned.zig) added: a small panic
  handler and no per-thread signal stack (see the
  [E1 TLS follow-up](../e1/RESULTS.md)). Safety checks stay on. Run C (this
  report) puts `ReleaseSafeTuned` into the APK; run B put `ReleaseSafe`.

## Results

Native library per ABI (stripped; xz as in E4):

| Core | ABI | Raw KiB | xz KiB |
|---|---|---:|---:|
| Zig `ReleaseSafe` | arm64-v8a | 215.8 | **71.8** |
| Zig `ReleaseSafe` | x86_64 | 283.8 | **87.6** |
| Zig `ReleaseSafeTuned` | arm64-v8a | 10.0 | **4.2** |
| Zig `ReleaseSafeTuned` | x86_64 | 9.3 | **3.9** |
| Zig `ReleaseSmall` | arm64-v8a | 7.1 | 2.8 |
| Zig `ReleaseSmall` | x86_64 | 6.8 | 2.8 |
| Rust + `jni` | arm64-v8a | 263.9 | **109.7** |
| Rust + `jni` | x86_64 | 292.1 | **124.2** |

APK (both ABIs, release, R8; native libraries stored uncompressed, as AGP
does for `minSdk` ≥ 23):

| Flavor | APK KiB | Native libs KiB | DEX KiB | Other KiB |
|---|---:|---:|---:|---:|
| zig (`ReleaseSafeTuned`, run C) | 79.7 | 19.2 | 22.8 | 15.9 |
| zig (`ReleaseSafe`, [run B](results/run-b/apk-zig.json)) | 562.2 | 499.5 | 22.8 | 15.9 |
| rust (run C) | 618.5 | 556.0 | 22.8 | 15.9 |

Glue code (non-blank, non-comment lines):

| Part | Lines |
|---|---:|
| Kotlin host (`MainActivity.kt`, `Native.kt`), shared by both cores | 62 |
| Android build files (Gradle, manifest, R8 rule), shared | 83 |
| Zig core with JNI glue, no dependencies | 102 |
| Zig tuned build: shared `tuned.zig` (13) plus 2 lines in the core | 15 |
| Rust core with JNI glue (`lib.rs` 56 + `Cargo.toml` 17), `jni` crate | 73 |

Build (s, 4 vCPU, cold caches for the native builds; run C):

| Step | Zig | Rust |
|---|---:|---:|
| Core, arm64-v8a | 5.7 (`ReleaseSafe`), 2.9 (tuned), 2.7 (`ReleaseSmall`) | 6.3 |
| Core, x86_64 | 5.8, 3.0, 2.5 | 6.0 |
| Gradle `assemble…Release` | 58.6 (first; downloads AGP and dependencies) | 19.7 (second) |

Toolchain on disk (MiB): NDK 1,959; SDK platform 98; build tools 146 (AGP
also installed build tools 34); command-line tools 164; platform tools 22;
Gradle cache 822; Rust standard library 146 per Android target. Zig needs
nothing more than the NDK sysroot: it builds the library itself with a
libc paths file that points into the NDK
([results/zig-libc-aarch64-linux-android.txt](results/zig-libc-aarch64-linux-android.txt)).

Desktop JVM check (one run each; run C in [results/](results/), run B in
[results/run-b/](results/run-b/), run A in [results/run-a/](results/run-a/)):

| Check | Zig `ReleaseSafe` | Zig tuned | Zig `ReleaseSmall` | Rust + `jni` |
|---|---|---|---|---|
| Functional checks (echo, 64 KiB echo, non-BMP text and NUL, add, bad and overlong arguments, unknown op, assets, missing asset) | all pass | all pass | all pass | all pass |
| 200,000 calls from 4 threads | 0 wrong | 0 wrong | 0 wrong | 0 wrong |
| ns per `echo` call, run C / B / A | 108 / 109 / 76 | 108 / — / — | 116 / 114 / 78 | 461 / 459 / 295 |
| ns per 1 KiB asset call, run C / B / A | 303 / 291 / 222 | 273 / — / — | 304 / 283 / 196 | 631 / 649 / 451 |

ELF properties ([results/elf.txt](results/elf.txt)):

| Property | Zig `ReleaseSafe` | Zig tuned | Zig `ReleaseSmall` | Rust |
|---|---|---|---|---|
| `PT_TLS` segment | **256 KiB** (memsz 0x40018) | none | none | none |
| `DT_NEEDED` | `libc.so` | `libc.so` | `libc.so` | `libc.so`, `libdl.so` |
| Exported symbols | 3 (the JNI functions) | 3 | 3 | 3 |
| 16 KiB `LOAD` and `GNU_RELRO` check | pass | pass | pass | pass |
| 16 KiB zip alignment in the APK (`zipalign -c -P 16`) | pass (run B) | pass (run C) | — | pass |

## Reading the numbers

- **The Android host is the same for both candidates (VERIFIED).** The
  Kotlin code, Gradle files and manifest do not change with the core
  language: only the `.so` files differ. A Zig or Rust runtime needs the
  same about 60 lines of Kotlin and 80 lines of build configuration. This
  confirms the assumption in
  [LANGUAGE_EVALUATION](../../../specs/core/LANGUAGE_EVALUATION.md) that
  Android needs a thin Kotlin/JNI host whatever the core language.
- **JNI glue effort is small in both languages.** Zig uses the raw function
  table by index: 6 entries, about 30 lines, no dependencies, and a check
  against `jni.h` to catch wrong indices. Rust uses the `jni` crate, which
  is shorter and type-checked, but brings 30 more packages into `Cargo.lock`
  (many of them build-time or Windows-only).
- **Size gap on Android is below the ADR's 40% (VERIFIED for this
  prototype).** Zig `ReleaseSafe` is about 35% smaller than Rust on
  arm64-v8a (71.8 vs 109.7 KiB xz) and about 30% smaller on x86_64. The desktop gap was
  68–69% (E4), but there Rust carried wry and tao. Here Rust carries only
  the standard library and the `jni` crate. The source of the Rust bytes
  was not analyzed (**UNVERIFIED**). The APK difference is 56 KiB (9%),
  because both APKs carry two ABIs uncompressed and the same DEX.
  ADR 0004 names the three desktops, not Android, so this does not decide
  it. It shows that the gap depends on what the core links.
- **`ReleaseSmall` is about 3 KiB.** Without safety checks the Zig core is
  almost only the JNI glue and the page. The 70 KiB in `ReleaseSafe` is
  the standard library's panic and stack-trace code, as in E4.
- **The tuned build keeps the safety checks at about 4 KiB (VERIFIED).**
  With the small panic handler, the Zig core is 4.2 KiB xz on arm64-v8a,
  96% smaller than Rust, and the APK drops from 562 to 80 KiB. It passes
  the same JVM checks at the same speed. The panic message is shorter (no
  stack trace).
- **Zig `ReleaseSafe` needs Android 10 (API 29) or newer (REPORTED, not
  run).** The library has the same 256 KiB thread-local block found in E1
  and E4. Android supports ELF TLS only from API 29; below that, the NDK
  uses emulated TLS
  ([bionic notes](https://android.googlesource.com/platform/bionic/+/HEAD/android-changes-for-ndk-developers.md#elf-tls-available-for-api-level-29),
  [design](https://android.googlesource.com/platform/bionic/+/HEAD/docs/elf-tls.md)).
  Zig did not emit emulated TLS (no `__emutls` symbols). So the library
  should not work on Android 8–9, the minimum in the target matrix. On API
  29+, bionic allocates the block for a loaded library lazily, per thread
  that touches it. The memory cost per thread was not measured. Rust and
  Zig `ReleaseSmall` have no TLS segment. **A Zig runtime must remove this
  block or raise `minSdk` to 29.** The tuned build removes it
  (`signal_stack_size = null`; VERIFIED by the ELF report: no `PT_TLS`, no
  `__emutls` symbols). Whether it then loads on API 26–28 still needs a
  device (**no evidence**).
- **16 KiB page alignment is not the default for NDK r27 or Zig on x86_64
  (VERIFIED).** In the first full run, the Rust libraries (both ABIs) and
  the Zig x86_64 library had 4 KiB `LOAD` alignment; Zig arm64 had 64 KiB
  ([results/run-a/elf-default-alignment.txt](results/run-a/elf-default-alignment.txt)).
  Google Play requires 16 KiB support for apps targeting API 35+ on 64-bit
  devices. Both linker flags work in both languages, and the size did not
  change. NDK r28 aligns to 16 KiB by default
  ([page-size guide](https://developer.android.com/guide/practices/page-sizes)).
- **Per-call JNI cost: Zig about 4× lower on HotSpot.** Zig passes the
  modified UTF-8 bytes through, and Rust's `jni` crate decodes them to a
  `String` and encodes the reply. Both are well under 1 µs, small against
  a WebView message round trip (about 60 µs on WebKitGTK, E3). The numbers
  vary by 30–50% between runs on this shared builder, and ART may differ
  (**no evidence**).
- **Build cost on Android is dominated by the Android toolchain, not the
  core language.** The NDK (2 GiB), SDK parts (430 MiB) and Gradle cache
  (820 MiB) are needed by both. Rust adds 146 MiB per Android target. Zig
  adds nothing beyond its own toolchain. Native builds take about 6 s
  for each candidate.

## Limits

- **Nothing ran on Android.** The APKs, the WebView page
  ([web/index.html](web/index.html)), the web message listener and the
  asset interception were built but not executed. The builder has no KVM and no CPU
  virtualization extensions, so the emulator could not use
  [VM acceleration](https://developer.android.com/studio/run/emulator-acceleration);
  an unaccelerated emulator was not tried. A device or a KVM host is
  needed ([hosts table](../README.md#hosts-still-needed)).
- The 256 KiB TLS finding for API 26–28 is from Android documentation, not
  a test on such a device.
- The JNI timing is from a desktop JVM, not ART.
- The cores are minimal. A real runtime core adds code in both languages.
- iOS (Swift/Objective-C host) is not done; it needs macOS.
- Gradle 8.11.1, AGP 8.7.3 and Kotlin 2.1.0 are older than the newest
  releases on the run date. AGP warned that the SDK index is newer than it
  understands; the build was not affected.

## Earlier runs

- Runs 1–5 (smoke): NDK version lookup (the `sdkmanager` list output
  changed), Zig libc paths file fields (`darwin_sdk_dir`, `cc_dir`), a Zig
  pointer-alignment cast, and Cargo's target directory set by the builder.
- Run 6 (run A): first complete run, with default page alignment; its JVM
  results and ELF report are in [results/run-a/](results/run-a/).
- Run 7: 16 KiB `max-page-size` only. Run 8 (run B): `common-page-size`
  added and the `GNU_RELRO` check; `ReleaseSafe` in the APK. Its files are
  in [results/run-b/](results/run-b/).
- Run 9 (run C, 2026-12-09): the tuned Zig build added and put into the
  APK; this report.
