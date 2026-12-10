# E4 results — module selection (Linux x64)

Status: **done on Linux** for Zig, Rust and C++ (C++ added 2026-12-10). Prototype numbers for the module selection
question in [ARCHITECTURE](../../../specs/core/ARCHITECTURE.md#module-selection)
and a size re-check for
[ADR 0004](../../../specs/decisions/0004-runtime-language.md). They are not a
Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, Xvfb),
  WebKitGTK 2.54.3, GCC 14.2, GNU ld 2.44, run 2026-12-09. Script:
  [run.sh](run.sh); harness: [measure.py](measure.py).
- One module ABI in C for both languages, [API.md](API.md). A core and nine
  modules, written twice:
  - candidate C: [zig/](zig/), Zig 0.17.1, `ReleaseSafe`;
  - candidate R: [rust/](rust/), Rust 1.100.1, wry 0.53.5 and tao 0.34.8 for
    the core, gtk-rs 0.18 and rusqlite 0.43 (bundled SQLite 3.54.1) in the
    modules. Release profile: LTO, `opt-level = "s"`, one codegen unit,
    `panic = "abort"`, stripped.
- Modules are thin wrappers over GLib, GTK and SQLite: `fs`, `clipboard`,
  `dialog`, `shell`, `notification`, `menu` (profile `standard`), plus
  `store`, `process` and `sql` (profile `full`). Profile `minimal` is the
  core only. The Zig `sql` module links the same `libsqlite3.a` that the
  Rust build compiled, so both carry identical SQLite code.
- Mechanisms:
  - **profile**: one prebuilt binary per profile (Rust: Cargo features;
    Zig: one compilation unit per profile);
  - **kit**: prebuilt objects relinked for the exact module set. Rust:
    rustc's link line, replayed by [kit_link.py](kit_link.py) without
    rustc. Zig: one object per module, linked by `zig cc` (**kit**) or by
    the system `cc` with GNU ld (**kitcc**);
  - **dyn**: the minimal binary plus one shared library per module, loaded
    with `dlopen` at startup.
- Static modules register through a linker section (`tureen_mods`) that
  the core walks; no central list exists in the core.
- Every variant passes one functional test page
  ([web/index.html](web/index.html)): module list, a ping per module, a real
  call per module (file write/read/stat, clipboard round trip, menu, key
  store, process, SQL), and an unknown operation that must be rejected.
- Sizes: every file stripped, then xz per file. Startup: 3 warm-ups, then 30
  runs; the binary initializes GTK and all modules, prints its timings
  and exits before creating the WebView.

## Results

| Lang | Mechanism | Profile | Files | Raw KiB | xz KiB | Module init µs (median) |
|---|---|---|---:|---:|---:|---:|
| Zig | profile | minimal | 1 | 260 | **78** | 1.4 |
| Zig | profile | standard | 1 | 271 | **82** | 1.9 |
| Zig | profile | full | 1 | 1,256 | **566** | 6.1 |
| Zig | kit (zig cc) | minimal | 1 | 211 | 75 | 4.0 |
| Zig | kit (zig cc) | standard | 1 | 785 | 107 | 14.4 |
| Zig | kit (zig cc) | full | 1 | 1,960 | 602 | 20.7 |
| Zig | kit (system cc) | minimal | 1 | 225 | 76 | 6.2 |
| Zig | kit (system cc) | standard | 1 | 826 | 113 | 14.5 |
| Zig | kit (system cc) | full | 1 | 2,048 | 614 | 20.8 |
| Zig | dyn | minimal | 1 | 260 | 78 | 8.4 |
| Zig | dyn | standard | 7 | 1,051 | 312 | 873 |
| Zig | dyn | full | 10 | 2,360 | 881 | 1,225 |
| Rust | profile | minimal | 1 | 685 | **250** | 10.2 |
| Rust | profile | standard | 1 | 712 | **259** | 18.7 |
| Rust | profile | full | 1 | 1,790 | **766** | 23.9 |
| Rust | kit | minimal | 1 | 1,854 | 769 | 5.4 |
| Rust | kit | standard | 1 | 1,890 | 778 | 14.7 |
| Rust | kit | full | 1 | 1,962 | 804 | 19.4 |
| Rust | dyn | minimal | 1 | 685 | 250 | 18.1 |
| Rust | dyn | standard | 7 | 2,284 | 934 | 1,008 |
| Rust | dyn | full | 10 | 4,173 | 1,789 | 1,256 |

All 21 variants passed the functional test. GTK initialization took 29–31 ms
in every variant, and spawn to exit took 58–64 ms (median).

Per-module shared libraries (xz KiB): Rust 111–131 each, `sql` 609. Zig
`clipboard`, `dialog`, `process` and `shell` 2 each; `fs`, `menu`,
`notification` and `store` about 76 each; `sql` 491.

What a link kit has to ship, besides a linker:

| Kit | Files | Raw | tar.xz |
|---|---:|---:|---:|
| Zig objects + `libsqlite3.a` | 11 | 4.5 MiB | 692 KiB |
| Rust objects + every rlib on the link line | 134 | 194 MiB | 37.5 MiB |
| Linker: Zig toolchain tarball | — | — | 54.8 MiB |
| Linker: system GCC and binutils packages (installed size) | — | 103.6 MiB | — |

Build and link times on 4 vCPU (s):

| Step | Rust | Zig |
|---|---:|---:|
| Profile `minimal`, cold | 47.8 | 5.5 |
| Profile `standard`, then `full` | 5.8, 26.4 | 2.6, 2.7 |
| All kit objects | 62.3 (separate non-LTO build) | 17.9 |
| Kit link, one profile | 0.04 | 0.04 (zig cc, warm); 0.2 (system cc) |

Raw data: [results/](results/).

## Reading the numbers

- **Size gap, Zig vs Rust (VERIFIED for this prototype).** With profiles,
  Zig is 69% smaller than Rust for `minimal` (78 vs 250 KiB xz) and 68%
  for `standard` (82 vs 259 KiB). For `full` it is only **26%** smaller (566
  vs 766 KiB), because both carry the same SQLite code (about 480–510 KiB
  xz). A fixed C dependency counts the same in both languages, so the
  relative gap shrinks as such dependencies grow. The ≥40% rule in ADR 0004
  passes for `minimal` and `standard` and fails for `full`. **The ADR must
  name the profile (or the code without shared C libraries) that the rule
  applies to.**
- **The E1 gap held as the runtime grew.** The Zig core with registry,
  section walk and `dlopen` support is 78 KiB xz; the E1 hello world was
  76 KiB. Rust stayed near 250 KiB. The six `standard` modules added 4 KiB
  (Zig) and 9 KiB (Rust), because they mostly call GTK.
- **Profiles cost little here.** `standard` over `minimal` is 4–9 KiB. Only
  SQLite is large. A profile that leaves out large C libraries, and an
  optional module for them, keeps most of the benefit of an exact module
  set.
- **The link kit did not pay off.**
  - Rust: the kit has to be built without LTO, so even the `minimal` kit
    binary is 769 KiB xz, 3× the `minimal` profile. The kit itself is 37.5
    MiB compressed (all dependency rlibs). It also needs the unstable
    `-Zshare-generics=no` (through `RUSTC_BOOTSTRAP=1`): at `opt-level = "s"`
    rustc shares generic code between crates, so the core needed symbols
    that only existed in module crates that were left out.
  - Zig: the kit is small (692 KiB compressed). But each module object
    carries its own copy of the standard-library code it uses, so the
    `standard` kit binary (107 KiB) is larger than the `standard` profile
    (82 KiB). The system linker works if the objects are built as
    position-independent code without stack probes (`-fPIC
    -fno-stack-check`). Otherwise they call `__zig_probe_stack` from Zig's
    compiler-rt, and GNU ld cannot find it.
  - Both need a linker on the developer's machine: the Zig toolchain (55
    MiB) or a system C toolchain.
- **Loadable modules are the largest and slowest.** Each Rust module
  library carries its own standard library (111–131 KiB xz each), and so
  do the Zig modules that use safety-check panics (about 76 KiB). Loading
  six or nine libraries took 0.9–1.3 ms, compared with under 25 µs for
  static modules. That is small next to GTK initialization (30 ms), but it
  is per launch, and each library is one more file to sign and verify.
- **Linker sections need care with lld.** lld drops a section that only
  `__start_`/`__stop_` symbols reference when it collects unused sections.
  Zig has no option for `-z nostart-stop-gc`. Each Zig module therefore puts
  a pointer to its entry in a retained (`SHF_GNU_RETAIN`) section, which is
  what Rust's `#[used]` produces. Turning section collection off instead
  added about 190 KiB (raw) to the Zig binary (smoke run 5).
- **Recommendation (superseded by the C++ follow-up and
  [ADR 0007](../../../specs/decisions/0007-module-selection.md)):** profiles, as the architecture spec
  already assumes, with large C libraries (SQLite) as separate optional
  modules rather than inside a profile. Neither the link kit nor loadable
  modules reduced size in this prototype. Re-evaluate the link kit only if
  real modules turn out much larger than these thin wrappers.

## C++ follow-up (2026-12-10)

After [ADR 0004](../../../specs/decisions/0004-runtime-language.md) chose
hardened C++, the core and the nine modules were ported to C++ with the same
ABI, page and checks: [cpp/](cpp/), script [run_cpp.sh](run_cpp.sh), raw data
[results/cpp/](results/cpp/). Same builder class, GCC 14.2, GNU ld 2.44,
WebKitGTK 2.54.3, run 2026-12-10.

- Flags: the ADR 0004 hardening set (`-D_FORTIFY_SOURCE=3
  -D_GLIBCXX_ASSERTIONS -fstack-protector-strong -fstack-clash-protection
  -fcf-protection=full -ftrivial-auto-var-init=zero`), `-Os`, PIE, full
  RELRO, `BIND_NOW`, non-executable stack. Profiles and loadable modules use
  LTO; the kit objects do not.
- SQLite: the amalgamation from the same `libsqlite3-sys` 0.40.0 crate
  (SQLite 3.54.1, crate checksum verified), compiled once with the crate's
  unconditional defines.
- Kit: one object per module plus the core, linked by the system `c++`
  driver with `--gc-sections`. No special flags were needed.

| Mechanism | Profile | Files | Raw KiB | xz KiB | Module init µs (median) |
|---|---|---:|---:|---:|---:|
| profile | minimal | 1 | 26 | **8** | 3 |
| profile | standard | 1 | 42 | **12** | 4 |
| profile | full | 1 | 1,114 | **514** | 7 |
| kit | minimal | 1 | 26 | 8 | 5 |
| kit | standard | 1 | 42 | 13 | 5 |
| kit | full | 1 | 1,114 | 515 | 8 |
| dyn | minimal | 1 | 26 | 8 | 13 |
| dyn | standard | 7 | 111 | 24 | 736 |
| dyn | full | 10 | 1,225 | 532 | 1,131 |

All 9 variants passed the functional test. All 18 binaries (apps and the
module libraries) are PIE or shared objects with full RELRO and a
non-executable stack. Spawn to exit took 48–50 ms (median), not comparable
with the 58–64 ms above because it is a different run.

The kit is 11 objects, 2.3 MiB raw, 585 KiB tar.xz; SQLite is most of it.
Build times (4 vCPU): SQLite object 16.5 s once; profiles 0.7–2.2 s each;
all kit objects 2.0 s; kit link 0.13–0.17 s; each module library 0.2–0.4 s.

Reading:

- **C++ is the smallest in every mechanism (VERIFIED for this
  prototype).** Profile `standard`: 12 KiB xz against 82 (Zig) and 259
  (Rust). Profile `full`: 514 against 566 and 766; SQLite is about 500 KiB
  of it. The C++ binaries carry no language runtime: they link the system
  `libstdc++`, which GTK systems already have.
- **The kit works with C++.** An exact module set costs at most 1 KiB more
  than the matching profile, the kit is small, and the system C++ driver
  links it without special flags. It still needs a C++ toolchain on the
  developer's machine.
- **Loadable modules are small in C++ but still slow to load.** The six
  `standard` libraries add 16 KiB xz, but loading them takes about 0.7 ms
  against 5 µs for static modules, and each library is one more file to
  sign and verify.
- **Linker sections: entries must be pointers.** The first C++ run lost
  six of nine modules in the profile and kit builds. The likely cause
  (inferred, not inspected) is padding: the compiler may align a 24-byte
  struct to more than its size, so a walk with a 24-byte stride reads
  gaps. The section now holds 8-byte pointers to the entries, as the Zig
  modules already did, and every module was found. The `retain` attribute keeps them through
  `--gc-sections`.
- Some module libraries show no fortified calls or stack protector: they
  contain no call or buffer those features apply to.

## Limits

- Linux x64 only. Windows and macOS linkers (link.exe, ld64) and code
  signing for loadable modules were not tested.
- The modules are thin wrappers; real modules with more logic would grow
  the per-module cost, and the gap between profiles and exact sets.
- Startup was measured to the end of module initialization, without a
  WebView. E1 covers the full startup.
- Memory was not measured. The Zig ReleaseSafe binaries carry a 256 KiB
  thread-local block, like E1's
  ([E1 follow-up](../e1/RESULTS.md#follow-up-where-the-extra-zig-releasesafe-memory-goes); [results/tls-check.txt](results/tls-check.txt)).
  It costs memory per thread, not file size.
- Build times include caches: the Zig loadable modules reused the object
  cache of earlier steps (0.06–2.5 s), and the first Rust loadable module
  with GTK took 36 s for dependencies with a different crate type.

## Earlier runs

- Smoke runs 1–3: the Rust kit failed (silent error, object name pattern,
  then shared generics).
- Smoke runs 4–5: the Zig build failed with lld section collection, then
  passed with section collection turned off (too large; replaced).
- Smoke run 6 and full run 1: all variants passed, but the system-cc Zig kit
  failed on PIE relocations and then on `__zig_probe_stack`.
- Full run 2: the Zig and Rust report.
- C++ follow-up: quick run 1 failed to compile (`g_remove` and `g_rename`
  are macros for `remove` and `rename`); quick run 2 lost modules (section
  gaps, above); quick run 3 and the full run passed.
