# E3 results — call lifecycle (Linux x64, WebKitGTK)

Status: **done on Linux.** Prototype numbers for the call, cancellation and
stream rules in [IPC](../../../specs/core/IPC.md#cancellation-and-timeouts).
They are not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, Xvfb),
  WebKitGTK 2.54.3, GCC 14.2, clang 19.1.7, run 2026-12-09. Script:
  [run.sh](run.sh); host (C): [host.c](host.c); page: [page.html](page.html).
- Calls use the script message handler with reply, the channel E1 and E6
  recommend for ordinary calls. Each call carries an id; the host keeps it
  in a per-window table until it replies.
  - `echo` replies at once.
  - `sleep` completes from a main-loop timer (stands for asynchronous I/O).
  - `spin` runs on one of 8 worker threads, keeps the CPU busy and checks
    a cancellation flag every millisecond (stands for blocking work).
- The page wraps calls like the SDK would: an `AbortSignal` rejects the
  promise with `E_CANCELLED` at once and sends `cancel`. A late reply is
  ignored. The page counts any promise that settles twice.
- Streams use E5's binary channel with explicit credit. JS fetches chunk
  `seq` of a stream with its consumed count `ack`. The host produces a chunk
  only when it is requested, and refuses any request with
  `seq ≥ ack + window`.
- Window close and navigation cancel every call and stream of the page
  ([IPC](../../../specs/core/IPC.md#cancellation-and-timeouts)): the host drops
  the stored replies, removes timers, flags workers, and fails pending
  chunk requests.
- One process run:
  - one main window runs all checks, then navigates away with 508 calls and
    a stream in flight;
  - then 50 windows open and close in turn. Each one closes 100 ms after it
    starts 1,016 calls and a stream.
  - Afterwards the host waits for its workers and prints its object
    counters.
- 3 runs. A separate AddressSanitizer + LeakSanitizer build ran the same
  program with 10 window cycles.

## Results

Round trip of sequential `echo` calls, measured in the host with a monotonic
clock (interval between consecutive call arrivals; 1,999 intervals, median
of 3 runs):

| Mean µs | p50 µs | p95 µs | p99 µs | Max µs |
|---:|---:|---:|---:|---:|
| 70.5 | 59.9 | 93.7 | 148.4 | 3,308 |

10,000 concurrent calls (median of 3 runs):

| Calls | In-flight limit | Wall ms | Succeeded | `E_LIMIT` | Host max in flight |
|---|---:|---:|---:|---:|---:|
| `sleep` 20 ms | 1,024 (spec default) | 96 | 3,669 | 6,331 | 1,024 |
| `sleep` 20 ms | 16,384 | 102 | 10,000 | 0 | 4,827 |
| `echo` | 16,384 | 95 | 10,000 | 0 | — |

Every one of the 10,000 promises settled, and none settled twice.

Cancellation: 1,000 `sleep` calls of 2 s and 64 `spin` calls of 200 ms;
after 100 ms every second one is aborted (532 aborts). Same result in all 3
runs:

| Check | Result |
|---|---|
| Aborted promises rejected with `E_CANCELLED` | 500 of 500 `sleep`, 32 of 32 `spin` |
| Calls not aborted that succeeded | 500 of 500 `sleep`, 32 of 32 `spin` |
| Time from abort to rejection of all 532 promises | 4–13 ms (JS clock, 1 ms resolution) |
| Cancels received by the host | 532 |
| Blocking workers that saw the flag and stopped early | 32 |
| Host calls alive afterwards | 0 |

Credit-limited stream, 256 MiB (median of 3 runs):

| Chunk | Window | ms | MiB/s |
|---:|---:|---:|---:|
| 64 KiB | 4 | 1,141 | 224 |
| 64 KiB | 16 | 900 | 284 |
| 1 MiB | 4 | 742 | 345 |

Stream checks (all 3 runs):

- JS paused for 2 s after the first chunk: the host had produced 4 chunks
  (the window) before the pause and still 4 after it.
- A request beyond the window: refused.
- Stream cancelled after 100 of 1,024 chunks: the host freed it; the
  outstanding requests had been answered already or failed (0–1 failed).

Lifecycle and leaks:

| Check | Result (3 runs) |
|---|---|
| Duplicate in-flight id | second call rejected with `E_INVALID_ARGUMENT`, first succeeded |
| Unknown operation | `E_UNSUPPORTED` |
| Navigation with calls in flight | 508 calls cancelled; 0 calls, streams or chunk jobs alive 1.5 s later |
| 50 window closes with calls in flight | about 47,800 calls cancelled on close; about 840 worker completions arrived after cancellation and were dropped |
| Host objects alive at the end (calls, windows, streams, chunk jobs) | 0, 0, 0, 0 |
| WebKit child processes, first cycle / last cycle | 1 / 1 |
| UI process RSS, first cycle → last cycle | 174.0 → 174.0 MB, 159.8 → 165.4 MB, 163.5 → 171.2 MB |

In run 1, RSS rose by about 0.13 MB per cycle for 38 cycles, then fell back
to the starting value. The per-cycle values are in
[results/run-1.json](results/run-1.json).

AddressSanitizer run (10 cycles): **no memory errors**, host counters all 0
at the end. LeakSanitizer reported 245 leaks totaling 135 KB. None was
allocated inside a host callback: all of them were allocated by fontconfig,
Mesa, D-Bus or JavaScriptCore code called from `gtk_init` or the main loop
([results/asan-report.json](results/asan-report.json)).

Raw data: [results/](results/).

## Reading the numbers

- **The cancellation rules in the IPC spec work on WebKitGTK (VERIFIED for
  this prototype).** Every promise settled exactly once (more than 80,000
  calls per run), aborted calls rejected at once, and late completions were dropped
  in the host.
  - Dropping a stored reply without answering it was safe: after
    navigation, after window close, and in the AddressSanitizer build.
  - Blocking work stops only if it checks the flag. All 32 aborted `spin`
    calls stopped early.
- **The default limit of 1,024 in-flight calls per window is reachable.**
  A burst of 10,000 calls returned `E_LIMIT` for about 63% of them. The
  runtime stayed responsive, and every rejected call settled. Apps that
  issue large bursts need either a higher limit or a queue in the SDK. The
  host itself handled 4,800 calls in flight without trouble. **The SDK
  behavior on `E_LIMIT` (reject or queue) is not decided.**
- **Native-clock round trip: about 60 µs median, 150 µs p99** for a call
  with an immediate reply. This confirms E6's 51 µs (JS clock, averaged)
  and replaces E1's quantized IPC numbers. Pipelined calls are much
  cheaper: 10,000 concurrent `echo` calls took 95 ms, about 10 µs per call.
- **Credit-based streams give real backpressure (VERIFIED).** E5 showed
  that the engine itself reads a stream without limit. With one request
  per chunk and a credit check in the host, the producer stopped at the
  window while JS paused. The price is throughput: 224 MiB/s with
  64 KiB × 4, against 292 MiB/s for E5's uncontrolled stream. Larger
  chunks or windows recover most of it (345 MiB/s with 1 MiB × 4).
  **Recommendation (pending the IPC ADR): chunks of 256 KiB–1 MiB with a
  window of 4**, rather than the spec's 64 KiB, at least on WebKitGTK.
  Window and chunk size bound host memory to window × chunk per stream.
- **No leak in the host objects (VERIFIED), no clear process leak.** All
  counters returned to 0, LeakSanitizer found nothing allocated by host
  code, and the WebKit web process count stayed at one. RSS changes of
  6–8 MB over 50 windows in runs 2 and 3 are within the variation seen in
  run 1, which went up and came back. A longer run (thousands of windows)
  would be needed to rule out a slow leak in WebKit itself.

## Limits

- Linux and WebKitGTK only. WebView2 and WKWebView may behave differently
  with dropped replies and closed views (no evidence).
- Host in C, not in a candidate runtime language. The experiment tests the
  design rules and the engine's behavior, not Zig or Rust code.
- One window at a time; concurrent windows were not tested.
- The JS side is a test page, not the SDK. Timeouts (`timeoutMs`) use the
  same abort path and were not tested separately.
- The AddressSanitizer build instruments only the host. Memory errors
  inside WebKit or GLib would not be detected unless they crash.

## Earlier runs

- Smoke run 1: the ASan build failed (sanitizer runtime package missing).
- Smoke run 2: everything passed; the leak filter counted every report
  whose stack went through `main`, which is all of them. It was replaced by
  grouping by innermost host function (smoke run 3).
