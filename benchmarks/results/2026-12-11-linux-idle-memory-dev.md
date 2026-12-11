# Linux idle memory: development note (2026-12-11)

**This is not a protocol run.** It is an informal before/after check made
while changing the Linux PAL. It does not replace the
[registered comparison](2026-12-10-tureen-vs-tauri-linux.md) and does not
feed any product gate. The official rerun under the
[hello protocol](../hello/protocol.md) is separate.

## Setup

One disposable builder: Debian 13, Linux 6.18, x86-64, 4 vCPU,
7,964 MiB RAM, GCC 14.2.0, GTK 3.24.49, WebKitGTK 2.54.3 under Xvfb, Mesa
25.0.7. The builder had **no `/dev/dri` device**, so every OpenGL context
was Mesa's software rasterizer (llvmpipe).

All variants were built on that machine in the same job: Tureen at the
`main` commit before the change (`base`), Tureen with the change (`new`),
and one Tauri 2.13.0 release build of
[`benchmarks/hello/src-tauri`](../hello/src-tauri/) (default profile,
`cargo tauri build --bundles deb -- --locked`). Each Tureen variant used the
minimal release runtime and `tureen build` with the
[benchmark `tureen.json`](../hello/tureen.json).

A development sampler followed the sequence of
[`launch.py`](../hello/launch.py): a first launch and a warm launch per
round, one warm-up round excluded, network isolated, a fresh `HOME`, and
`smaps_rollup` summed over the whole process tree ten seconds after `load`.
It also kept the PSS of each process. Variants were interleaved round by
round. n = 10 warm samples per variant; FCP is page-reported
first-contentful-paint relative to process launch.

## Results

Median (min–max) of 10 samples. PSS and RSS in KiB.

| Variant | Process-tree PSS | UI process | Web process | Network process | Tree RSS | FCP first / warm (ms) |
|---|---:|---:|---:|---:|---:|---:|
| Tauri default | 278,135.5 (277,051–278,606) | 87,413.5 | 165,315.5 | 25,353.5 | 436,040 | 189.0 / 190.6 |
| Tureen `base` | 267,209.5 (262,351–267,746) | 80,984 | 160,813.5 | 25,405.5 | 423,236 | 178.0 / 169.1 |
| Tureen `new` | **164,270** (163,084–164,496) | 70,674.5 | 67,959.5 | 25,458 | 278,548 | 121.1 / 92.9 |

Tureen `new` / Tauri default: 0.5906 PSS. Tureen `new` / `base`: 0.6148.
Each tree had three processes in every sample.

A page that also creates a WebGL context, clears it to green and reads one
pixel back (not the benchmark workload) still returned `0,255,0,255` with
the change. Its tree PSS was 295,364 KiB for `base` and 255,957.5 KiB for
`new` (n = 10 each).

## What changed and why

The per-mapping breakdown of `base` showed that most of the web process
(51 MB anonymous memory, 28 MB of `libLLVM` and 6 MB of `libgallium`) came
from accelerated compositing on llvmpipe, and that the UI process kept
17.5 MB of free `malloc` heap after start-up.

1. **No usable GPU render node:** the PAL sets the WebKit hardware
   acceleration policy to `NEVER`, and on X11 it sets WebKit's
   `WEBKIT_DISABLE_DMABUF_RENDERER=1` before `main` (a value the user set is
   kept). With a readable and writable `/dev/dri/renderD*` node nothing
   changes. Web process: 160,813.5 → 67,959.5 KiB.
2. **After each page load:** the UI process calls glibc `malloc_trim(0)`
   once, one second later. In an earlier job on a builder with the same
   specification, trimming alone moved the tree from 267,258 to
   253,240 KiB (n = 10 each), mostly `[heap]` 17.5 → 3.3 MB.

Measured and not adopted (same earlier jobs, n = 10 each, tree PSS medians
against 267,388 KiB for `base`): cache model `DOCUMENT_VIEWER` 267,274;
`MALLOC_ARENA_MAX=2` 267,397; media, WebAudio, MediaStream and WebGL
settings off 267,560; `JSC_useJIT=0` 261,954;
`WEBKIT_SKIA_ENABLE_CPU_RENDERING=1` 253,482. The
`WEBKIT_DISABLE_COMPOSITING_MODE=1` variable had no effect on 2.54.3
(253,340 with trimming, against 253,240 for trimming alone).

## Boundaries

- **UNVERIFIED:** machines with a GPU render node. There the change is only
  the heap trim; its effect there was not measured.
- **UNVERIFIED:** Wayland sessions. The PAL leaves the DMA-BUF renderer on
  when it detects Wayland; only the acceleration policy applies.
- One machine, one WebKitGTK version, small n, no bootstrap interval.
