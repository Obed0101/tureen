# Tureen versus Tauri v2: Linux hello rerun (2026-12-11)

**VERIFIED on Linux, without a GPU, under Xvfb:** after the runtime change
that turns off WebKit's hardware acceleration when no GPU render node is
usable, Tureen's median idle memory was **162,073 KiB PSS** against
276,250 KiB for Tauri default, and **161,324 KiB** against 273,890.5 KiB
for Tauri optimized (0.587× and 0.589×; each pair on its own machine).
Median first paint was shorter than both comparators on first and warm
launches, and every 95% interval of the difference excludes zero.

**Most of that gap comes from the WebKit setting, not from the rest of the
runtime.** The same Tauri binaries, launched with
`WEBKIT_DISABLE_DMABUF_RENDERER=1` and `WEBKIT_DISABLE_COMPOSITING_MODE=1`
(a deviation from the protocol, below), used 168,938 KiB and
166,594 KiB. Against those, Tureen's PSS ratio was 0.959 and 0.968, and its
warm first paint was 23 ms and 14 ms shorter. These machines have **no GPU
and no `/dev/dri` device**. On a machine with a usable render node the
runtime change does not apply; that case was **not measured**. The
[previous run](2026-12-10-tureen-vs-tauri-linux.md), with WebKit's default
settings in both hosts, had Tureen at 0.968× PSS and **slower** to first
paint than both Tauri profiles.

The Tureen package grew by 6,124 B (deb) since the previous run. The
ten-project storage of Tauri default could not be measured: it did not fit
on the 16 GB disk. No Windows or macOS comparison follows from this report.

## What changed since 2026-12-10

Source `88590aa` ([#46](https://github.com/Obed0101/tureen/pull/46)):
when no readable and writable `/dev/dri/renderD*` node exists, the Linux
PAL sets the WebKit hardware acceleration policy to `NEVER` and, on X11,
sets `WEBKIT_DISABLE_DMABUF_RENDERER=1` before `main`. After each page
load the UI process calls `malloc_trim(0)` once. With a render node only
the trim applies. The
[development note](2026-12-11-linux-idle-memory-dev.md) has the
per-process breakdown that motivated it; it is not a protocol run.

## Setup

[Registered protocol](../hello/protocol.md), unchanged, on three
disposable machines started at the same time from one specification:
Debian 13, Linux 6.18, x86-64 AMD EPYC, 4 vCPU, 7,964 MiB RAM, 16 GB
ext2/ext3-family disk, **no GPU and no `/dev/dri` device**, GCC 14.2.0,
GTK 3.24.49, WebKitGTK 2.54.3 under Xvfb. Three build CPUs. Tureen 0.6.0
at `88590aa`, Tauri 2.13.0, tauri-cli 2.13.0, rustup 1.28.2, rustc and
Cargo 1.100.1. The resolved Cargo lock matched the
[tracked lock](../hello/src-tauri/Cargo.lock) on every machine. Network
was isolated during launches. Core exclusivity, power mode and display
performance are unverified.

| Machine | Series | Summary |
|---|---|---|
| A | Tureen and Tauri default: builds, edits, launches; then Tauri default with the no-GPU variables | [summary](2026-12-11-hello-linux/vs-default/summary.json), [variables](2026-12-11-hello-linux/vs-default/no-gpu-env/summary.json) |
| B | Tureen and Tauri optimized: builds, edits, launches; then Tauri optimized with the no-GPU variables | [summary](2026-12-11-hello-linux/vs-optimized/summary.json), [variables](2026-12-11-hello-linux/vs-optimized/no-gpu-env/summary.json) |
| C | Footprint only (`COMPARE_FOOTPRINT_ONLY=1`): all three profiles, ten projects each | [summary](2026-12-11-hello-linux/footprint/summary.json) |

Raw observations (`*.jsonl`), probes, tool versions and the clean-root
build result are in [`2026-12-11-hello-linux/`](2026-12-11-hello-linux/).
Each `no-gpu-env/` directory holds a copy of its machine's Tureen launch
file so that [`summary.py`](../hello/summary.py) can compute the ratios
unchanged.

### Deviations from the protocol

1. **Split across machines.** Each disposable machine could run one job of
   at most an hour, which does not fit all three profiles. The driver was
   changed only to select the Tauri profiles (`BENCH_VARIANTS`) and the
   number of projects (`BENCH_PROJECTS`); the
   [diff](2026-12-11-hello-linux/measure-deviation.diff) is recorded.
   Machines A and B built one project per profile. Each comparison uses
   only samples from one machine; no sample is pooled across machines.
   The Tureen series on A and B are two independent runs.
2. **No-GPU variables for Tauri.** After the protocol launches, the same
   installed Tauri executable was launched again with
   [`launch.py`](../hello/launch.py), 30 pairs plus one warm-up, a fresh
   `HOME`, the same network isolation, and
   `WEBKIT_DISABLE_DMABUF_RENDERER=1 WEBKIT_DISABLE_COMPOSITING_MODE=1`.
   Tureen's acceleration policy `NEVER` is an API call; Tauri has no
   environment variable for it, so `WEBKIT_DISABLE_COMPOSITING_MODE` is
   the closest one available without changing the app. The two variables
   were not measured separately, and Tauri does not call `malloc_trim`.
   This series ran **after** the protocol series, not interleaved with
   it, so an order effect is not excluded.

## Results

Repeated cells are **median / nearest-rank p95 (min–max; n)**. Other cells
are single observations. “Missing” means no qualifying observation.

| Metric | Tureen (A) | Tauri default (A) | Tureen (B) | Tauri optimized (B) |
|---|---:|---:|---:|---:|
| Clean, empty store (ms) | 85.89 / 89.59 (84.86–89.83; 30) | Missing | 81.87 / 83.99 (81.03–84.33; 30) | Missing |
| Clean, warm global cache (ms) | 84.23 / 86.02 (83.27–86.56; 30) | Missing | 80.17 / 82.61 (79.52–82.71; 30) | Missing |
| Incremental frontend edit (ms) | 83.99 / 85.77 (83.22–89.34; 30) | 16,630.84 / 17,829.85 (15,880.82–19,423.04; 30) | 80.59 / 82.37 (79.21–82.45; 30) | 27,373.51 / 28,896.69 (26,385.14–29,970.46; 30) |
| First launch, uncontrolled cache, FCP (ms) | 137.25 / 171.95 (122.76–214.07; 30) | 218.77 / 237.82 (199.66–428.67; 30) | 121.99 / 144.94 (111.03–179.88; 30) | 186.77 / 206.94 (169.1–251.22; 30) |
| Warm launch, FCP (ms) | 103.35 / 121.77 (88.32–182.77; 30) | 213.02 / 236.22 (180.36–245.55; 30) | 93.35 / 104.5 (82.5–104.9; 30) | 185.93 / 198.88 (171.99–201.76; 30) |
| Idle process-tree PSS (KiB) | 162,073 / 162,249 (156,850–162,250; 30) | 276,250 / 276,755 (242,209–276,815; 30) | 161,324 / 162,203 (157,776–162,208; 30) | 273,890.5 / 274,132 (241,361–274,195; 30) |
| Idle process-tree RSS (KiB) | 277,234 / 277,520 (261,120–277,640; 30) | 435,290 / 435,828 (350,836–435,984; 30) | 277,344 / 277,608 (263,448–277,620; 30) | 432,022 / 433,136 (350,340–433,168; 30) |
| First project's first build (ms) | 86.95 | 95,179.08 | 82.51 | 78,598.19 |

Tauri with the no-GPU variables (deviation 2), same machines:

| Metric | Tauri default + variables (A) | Tauri optimized + variables (B) |
|---|---:|---:|
| First launch, uncontrolled cache, FCP (ms) | 157.43 / 170.71 (132.54–171.06; 30) | 132.49 / 143.91 (123.16–147.66; 30) |
| Warm launch, FCP (ms) | 126.73 / 137.2 (109.33–140.98; 30) | 107.16 / 120.21 (94.42–122.94; 30) |
| Idle process-tree PSS (KiB) | 168,938 / 169,158 (167,062–169,211; 30) | 166,594 / 166,735 (166,097–166,793; 30) |
| Idle process-tree RSS (KiB) | 285,004 / 285,248 (279,072–285,332; 30) | 282,734 / 282,884 (282,336–283,024; 30) |

No launch sample was missing. Every warm sample had three processes.

## Ratios and intervals

Tureen divided by the named Tauri series from the same machine. Brackets
are bootstrap 95% intervals of the difference of medians (Tureen minus
Tauri, row units; 10,000 resamples, seed 10).

| Metric | Limit | Versus default (A) | Versus default + variables (A) | Versus optimized (B) | Versus optimized + variables (B) |
|---|---:|---:|---:|---:|---:|
| Incremental frontend edit (ms) | None | 0.0050504; [-16,728.32 to -16,410.79] | Not run | 0.0029441; [-28,032.57 to -27,014.93] | Not run |
| First launch, uncontrolled cache, FCP (ms) | None | 0.62736; [-87.56 to -72.34] | 0.87179; [-25.63 to -11.66] | 0.65313; [-69.73 to -60.3] | 0.92071; [-13.92 to -5.55] |
| Warm launch, FCP (ms) | None | 0.48516; [-113.19 to -102.28] | 0.81554; [-27.04 to -18.94] | 0.50209; [-96.34 to -84.84] | 0.87114; [-17.62 to -9.12] |
| Idle process-tree PSS (KiB) | 1.10 | 0.58669; met; [-114,289 to -114,089] | 0.95936; [-6,947 to -6,793] | 0.58901; met; [-112,667 to -112,469] | 0.96837; [-5,339 to -5,196] |
| Idle process-tree RSS (KiB) | None | 0.63689; [-158,246 to -157,888] | 0.97274; [-7,924 to -7,660] | 0.64197; [-155,502 to -154,354] | 0.98094; [-5,488 to -5,252] |
| First project's first build (ms) | None | 0.00091358 | Not run | 0.0010497 | Not run |

The gate decisions use only the protocol series. The columns with the
variables are descriptive.

## Footprint run (machine C)

Single observations in bytes. Ratios are Tureen divided by Tauri.

| Metric | Tureen | Tauri default | Tauri optimized | Tureen/default | Tureen/optimized | Limit |
|---|---:|---:|---:|---:|---:|---|
| Distribution (tar.gz / deb) | 281,359 | 3,108,582 | 1,434,604 | 0.09051 | 0.19612 | ≤1.10: both met; different formats |
| Matched installer (deb / deb) | 225,168 | 3,108,582 | 1,434,604 | 0.072434 | 0.15695 | ≤1.10: both met |
| Extracted tree, apparent | 670,915 | 11,675,719 | 3,490,615 | 0.057462 | 0.19221 | None |
| Extracted tree, allocated | 688,128 | 11,735,040 | 3,551,232 | 0.058639 | 0.19377 | None |
| Executable alone | 665,816 | 11,480,776 | 3,295,672 | 0.057994 | 0.20203 | None |
| First project's first build (ms) | 112 | 114,208.35 | 99,894.17 | 0.00098067 | 0.0011212 | None |
| Ten projects with globals, apparent | 6,568,276 | Missing | 2,104,973,625 | Missing | 0.0031204 | ≤0.20: optimized met |
| Ten projects with globals, allocated | 7,004,160 | Missing | 2,164,617,216 | Missing | 0.0032357 | ≤0.20: optimized met |

The Tauri default series stopped after **five** projects, at
6,848,202,996 B apparent / 6,978,940,928 B allocated: the driver refused
to start the sixth build with 1,369,190,400 B free, against the
2,285,871,104 B it reserves. The protocol forbids extrapolating, so the
default storage gate has no result in this run. The previous footprint
run, on a machine with more free space, measured 13,045,080,064 B
allocated for ten default projects.

Of Tureen's apparent total, the project trees held 2,825,845 B, the store
671,351 B and the CLI 3,071,080 B. Optimized kept 4,188,107 B in the
projects and 1,223,363,078 B in the shared target, plus the Cargo home
(249,147,390 B) and rustup home (628,275,050 B).

## Compared with 2026-12-10

Different machines of the same specification and different source
commits, so these differences are descriptive: no interval spans two runs.

| Metric (median) | Tureen 12-10 | Tureen 12-11 (A / B) | Tauri default 12-10 → 12-11 | Tauri optimized 12-10 → 12-11 |
|---|---:|---:|---:|---:|
| Idle PSS (KiB) | 267,012 | 162,073 / 161,324 | 275,802.5 → 276,250 | 273,923 → 273,890.5 |
| First launch FCP (ms) | 247.73 | 137.25 / 121.99 | 217.6 → 218.77 | 220.4 → 186.77 |
| Warm launch FCP (ms) | 230.98 | 103.35 / 93.35 | 216.58 → 213.02 | 214.19 → 185.93 |
| Incremental edit (ms) | 86.52 | 83.99 / 80.59 | 16,164.59 → 16,630.84 | 31,695.95 → 27,373.51 |
| deb (B), footprint run | 219,044 | 225,168 | 3,108,444 → 3,108,582 | 1,434,618 → 1,434,604 |
| Executable (B) | 653,528 | 665,816 | 11,481,952 → 11,480,776 | 3,298,040 → 3,295,672 |
| Ten projects, allocated (B) | 6,483,968 | 7,004,160 | 13,045,080,064 → Missing | 2,165,248,000 → 2,164,617,216 |

Tauri's memory did not change between runs; Tureen's dropped by about
105,000 KiB. The optimized Tauri first paint was about 30 ms shorter in this
run with the same binary inputs, which shows the size of the variation
between machines.

## Where Tureen loses or the result is limited

- **The memory advantage is mostly a WebKit setting.** With two
  environment variables and no code change, Tauri's PSS came within
  about 4% of Tureen's (Tureen 4.1% lower on A, 3.2% lower on B). Tureen
  still used less in both comparisons, but that remaining margin is small and was measured in a
  non-interleaved series.
- **Only without a GPU.** On a machine with a usable `/dev/dri/renderD*`
  node Tureen keeps WebKit's defaults. In the previous run, with defaults
  in both hosts, Tureen's first paint was **slower** than Tauri's. The
  GPU case is **UNVERIFIED** for this source. Wayland sessions are also
  **UNVERIFIED**: there the PAL does not set the DMA-BUF variable.
- **Package size grew.** The Tureen deb grew from 219,044 B to 225,168 B
  and the executable from 653,528 B to 665,816 B since `f0a2011`. Both are
  still far below the Tauri packages.
- **Default storage missing.** The ten-project default comparison could
  not run on this disk (above).
- Xvfb is not a desktop session; startup on a real display is not
  measured. No cold-cache start, loaded memory, CPU or energy was
  measured.

## Product 1.0 decisions affected

Only criteria 2 and 3 of the
[earlier decisions](2026-12-10-tureen-vs-tauri-linux.md#product-10-decisions)
use this workload. On Linux, the deb and idle PSS gates were met again
against both profiles. The ten-project gate was met against optimized and
has no result against default in this run; the earlier footprint run still
stands for it. Windows and macOS remain without a matched comparison, so
both criteria stay **not met** overall.

## Reproduce

On a disposable Debian Linux x64 machine with a fresh work and result
directory, apply the [driver diff](2026-12-11-hello-linux/measure-deviation.diff)
and run, for machine A (use `BENCH_VARIANTS=optimized` for B):

```sh
export WORK=$(mktemp -d) RES=$PWD/results STAGES=compare BENCH_RUNS=30 CARGO_BUILD_JOBS=3
export COMPARE_HOSTS="tureen tauri" BENCH_VARIANTS=default BENCH_PROJECTS=1
runtime/ci/linux.sh
```

For machine C, set `COMPARE_FOOTPRINT_ONLY=1`,
`BENCH_VARIANTS="optimized default"` and `BENCH_PROJECTS=10`. The no-GPU
series uses the same command line as `measure.py`, with the two variables
added to the environment and a new `raw` directory:

```sh
sudo unshare --net -- setpriv --reuid="$(id -u)" --regid="$(id -g)" --init-groups \
  env HOME="$(mktemp -d)" raw="$RES/no-gpu-env" \
  WEBKIT_DISABLE_DMABUF_RENDERER=1 WEBKIT_DISABLE_COMPOSITING_MODE=1 \
  xvfb-run -a python3 benchmarks/hello/launch.py "$WORK"/hello-tauri.*/default/installed/usr/bin/hello default 30
```
