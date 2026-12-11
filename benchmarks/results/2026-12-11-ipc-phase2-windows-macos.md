# IPC benchmark, Phase 2 runtime, Windows and macOS hosted runners

Date: 2026-12-11. Scope: Tureen only. This report makes **no comparison**
with other frameworks, and it does not compare the three platforms with
each other: the machines differ in CPU, core count, load and WebView.

Method: [BENCHMARK_METHODOLOGY](../../specs/BENCHMARK_METHODOLOGY.md#ipc),
the same workloads and iteration counts as the
[Linux report](2026-12-10-ipc-phase2.md).
Workloads: [`runtime/apps/bench`](../../runtime/apps/bench/).
Runner: the opt-in [desktop bench workflow](../../.github/workflows/bench-desktop.yml),
30 process runs per platform, at commit `7a34370`
([run 48704447332](https://github.com/Obed0101/tureen/actions/runs/48704447332)).
Summary script: [`ci/bench_summary.py`](../../runtime/ci/bench_summary.py).

## Hosted CI VMs, not user hardware

Both machines are GitHub-hosted runners: shared virtual machines with no
display hardware, unknown neighbours and no control of power or CPU
frequency. They are not
[reference machines](../../specs/BENCHMARK_METHODOLOGY.md#reference-machines).
The numbers are a baseline for regressions on the same runner images. They
say nothing about speed on a user's laptop and must not be quoted as such.

## Machines

| Item | Windows | macOS |
|---|---|---|
| Runner image | `windows-2022`, image 20261129.381.1 | `macos-15` (arm64), image 20261130.0572.1 |
| OS | Windows Server 2022 Datacenter 10.0.20348 | macOS 15.8.2 (24H232) |
| CPU | AMD EPYC 9V74, 4 logical processors | Apple M1 (Virtual), 3 logical processors |
| Memory | 16,379 MiB | 7,168 MiB |
| WebView | WebView2 Runtime 131 (Edge 131 user agent) | WKWebView (WebKit 605.1.15 user agent) |
| Compiler | MSVC 19.44 (`cl.exe`), release, static WebView2 loader from SDK 1.0.4370.26 | Apple Clang 17.0.0, macOS SDK 15.5, release |

Full details: [Windows probe](../../runtime/results/windows-native/probe-bench.txt),
[macOS probe](../../runtime/results/macos/probe-bench.txt). The user agent
of each run is in its `selftest-bench-<n>.json`.

## Timer resolution

Neither page is cross-origin isolated (`crossOriginIsolated: false`). On
Windows the PAL drops the COOP and COEP headers because they remove the
WebView2 bridge ([RESULTS](../../runtime/RESULTS.md#windows-native-hosted-runner)).
On macOS the `tureen://` responses carry both headers, but WKWebView still
reports the page as not isolated; the cause was not investigated. Measured
page timer resolution:

| Platform | `performance.now()` resolution |
|---|---|
| Windows (WebView2) | 0.1 ms |
| macOS (WKWebView) | 1 ms |

As in the Linux report, the per-call round trip is therefore quantized, and
the report relies on the two measures that do not depend on the page
timer: the mean of 100-call batches, and the native monotonic clock
(`std::chrono::steady_clock`) for cancellation and events.

## Change to the event workload

The first hosted run used a fan-out generator that re-armed a 1 ms PAL
timer per event. The Windows PAL timer (`SetTimer`) fires about every
15.6 ms and the macOS one every few milliseconds, so only 316 (Windows) and
1109 (macOS) of 3000 events per window went out during the measurement
window. No event was lost; they were never sent. The generator now sends
every event that is due at each tick (event *k* is due *k* ms after the
start), which keeps 1000 events/s on average and sends them in bursts when
the timer is coarse. A 3-run check of the new generator on the Linux
builder gave 0 drops and event → acknowledgement p50 0.256 ms, in line
with the Linux report.

## Results

Each row gives the median of the 30 per-run values and the minimum and
maximum across runs.

| Metric | Windows median | Min | Max | macOS median | Min | Max |
|---|---|---|---|---|---|---|
| Round trip, per call, p50 | 0.1 ms (timer) | 0.1 | 0.1 | 0 ms (timer) | 0 | 0 |
| Round trip, per call, p95 | 0.2 ms (timer) | 0.2 | 0.2 | 1 ms (timer) | 1 | 1 |
| Round trip, per call, p99 | 0.2 ms (timer) | 0.2 | 0.3 | 1 ms (timer) | 1 | 1 |
| Round trip, batch mean, p50 | 0.089 ms | 0.088 | 0.090 | 0.20 ms | 0.14 | 0.24 |
| Round trip, batch mean, p95 | 0.098 ms | 0.094 | 0.123 | 0.27 ms | 0.20 | 0.41 |
| Round trip, batch mean, p99 | 0.105 ms | 0.100 | 0.189 | 0.32 ms | 0.21 | 1.04 |
| Cancellation, p50 | 1.180 ms | 1.170 | 1.206 | 0.264 ms | 0.185 | 0.431 |
| Cancellation, p95 | 1.215 ms | 1.191 | 1.685 | 0.625 ms | 0.330 | 6.507 |
| Cancellation, p99 | 1.303 ms | 1.192 | 2.102 | 0.703 ms | 0.413 | 8.139 |
| JSON throughput | 19,485 calls/s | 18,584 | 19,835 | 18,034 calls/s | 12,407 | 23,175 |
| Binary native → JS | 34 MB/s | 32 | 35 | 159 MB/s | 104 | 210 |
| Binary JS → native | 41 MB/s | 37 | 42 | 453 MB/s | 340 | 645 |
| Backpressure, memory growth | 0 KiB | 0 | 336 | 0 KiB | 0 | 144 |
| Event → acknowledgement, p50 | 4.06 ms | 3.90 | 5.73 | 2.65 ms | 1.28 | 3.23 |
| Event → acknowledgement, p95 | 7.81 ms | 7.44 | 11.21 | 6.38 ms | 3.02 | 10.33 |
| Event → acknowledgement, p99 | 9.98 ms | 8.75 | 13.26 | 10.83 ms | 5.29 | 19.90 |
| Event drops | 0 | 0 | 0 | 0 | 0 | 0 |

Backpressure memory is the working set of the app process on Windows and
its resident size on macOS (`/proc` `VmRSS` on Linux); the WebView
processes are not included.

Status: **VERIFIED** on these hosted runners: all 30 runs completed on each
platform, every window received all 3000 events, and the raw data is
published below. Not measured on user hardware.

## Observations

- **Binary transfer on Windows is slow.** Both directions run at 34 to
  41 MB/s, against 159 and 453 MB/s on the macOS runner. In the Windows
  PAL, stream chunks and call bodies pass through the
  `WebResourceRequested` handler as COM streams. The cause has not been
  profiled; it is **not tuned**.
- **Cancellation on Windows is bounded by the workload.** The `bench.spin`
  handler checks its token every 50 µs with `std::this_thread::sleep_for`.
  Windows rounds such short sleeps up to about 1 ms, which matches the
  narrow 1.17 to 1.21 ms p50 range. This is the likely cause
  (**UNVERIFIED**); the IPC share of the time is not isolated.
- **Event latency includes bursts.** With a coarse native timer, about 16
  events per tick (Windows) go to 5 windows at once, and each receiver
  acknowledges each event with a call. Queueing within a burst is part of
  the event → acknowledgement time. The Linux runner fires the timer every
  millisecond, so its figures do not have this component.
- **The macOS runner is noisy.** Throughput ranges span almost a factor of
  two across runs, and tail latencies have single-run outliers (cancellation
  p99 up to 8.1 ms, event p99 up to 19.9 ms).
- Backpressure holds on both: a slow consumer of a 64 MiB stream does not
  grow the app process memory by more than 336 KiB in any run.

## Raw data

- Windows: [bench-runs.json](../../runtime/results/windows-native/bench-runs.json),
  [bench-summary.md](../../runtime/results/windows-native/bench-summary.md),
  `runtime/results/windows-native/selftest-bench-<n>.json`.
- macOS: [bench-runs.json](../../runtime/results/macos/bench-runs.json),
  [bench-summary.md](../../runtime/results/macos/bench-summary.md),
  `runtime/results/macos/selftest-bench-<n>.json`.
- The same files are uploaded as the `bench-windows` and `bench-macos`
  artifacts of the workflow run.
