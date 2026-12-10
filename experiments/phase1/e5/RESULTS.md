# E5 results — binary channel (Linux x64, WebKitGTK)

Status: **done on Linux.** Windows (WebView2 shared buffers) and Android
(web messages) are not done; they need those hosts. These are prototype
numbers for the binary path in [IPC](../../../specs/core/IPC.md). They are
not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, Xvfb),
  WebKitGTK 2.54.3, libsoup 3.6.5, run 2026-12-09. Script: [run.sh](run.sh);
  host: [host.c](host.c); page: [page.html](page.html); memory sampler:
  [measure.py](measure.py).
- The page is served from the `tureen` custom scheme with
  `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy`, so it is
  cross-origin isolated.
- Transports (both directions, every transfer checked for length and
  content):
  - **fetch**: `fetch()` to `tureen://app/…`. Upload: POST body, which the
    host reads in full. Download: response body from a memory buffer with a
    known length.
  - **message_b64**: script message handler with reply, base64 strings in
    both directions (E6 showed that typed arrays cannot cross this channel).
- Sizes 1 KiB, 64 KiB, 1 MiB and 16 MiB; 300, 200, 40 and 8 iterations.
- Streaming download: a 256 MiB response of unknown length, produced on
  demand by a `GInputStream` subclass that counts the bytes the engine
  reads. Native read sizes 16 KiB, 64 KiB and 1 MiB.
- Backpressure: a 64 MiB stream. JS reads the first chunk, then stops
  reading for 2 s. The host reports how many bytes the engine had pulled
  from the stream before and after the pause.
- Streaming upload: `fetch()` with a `ReadableStream` body and
  `duplex: "half"`.
- Memory: RSS of the whole process tree sampled every 20 ms; peak per phase
  above the value at the phase start. 5 runs; medians shown.
- The API versions the host needs, from the installed GIR file:
  [results/api-versions.json](results/api-versions.json). The oldest is
  WebKitGTK 2.40 (request bodies, message replies).

## Results

| Transport | Size | Mean ms | MiB/s | Peak RSS above start MB |
|---|---:|---:|---:|---:|
| up.fetch | 1 KiB | 0.090 | 11 | 21.5 |
| up.message_b64 | 1 KiB | 0.063 | 15 | 2.0 |
| down.fetch | 1 KiB | 0.083 | 12 | 1.9 |
| down.message_b64 | 1 KiB | 0.063 | 15 | 2.3 |
| up.fetch | 64 KiB | 0.180 | 347 | 2.2 |
| up.message_b64 | 64 KiB | 0.555 | 113 | 18.0 |
| down.fetch | 64 KiB | 0.220 | 284 | 8.0 |
| down.message_b64 | 64 KiB | 0.295 | 212 | 26.3 |
| up.fetch | 1 MiB | 1.03 | **976** | 12.4 |
| up.message_b64 | 1 MiB | 6.10 | 164 | 22.6 |
| down.fetch | 1 MiB | 2.48 | **404** | 23.6 |
| down.message_b64 | 1 MiB | 3.70 | 270 | 111.5 |
| up.fetch | 16 MiB | 15.4 | **1,041** | 142.8 |
| up.message_b64 | 16 MiB | 94.9 | 169 | −14.6 |
| down.fetch | 16 MiB | 39.1 | **409** | 116.9 |
| down.message_b64 | 16 MiB | 62.3 | 257 | 95.5 |

Streaming download, 256 MiB, unknown length:

| Native read size | Reads in JS | ms | MiB/s |
|---:|---:|---:|---:|
| 16 KiB | 25,380 | 953 | 269 |
| 64 KiB | 26,168 | 878 | 292 |
| 1 MiB | 26,045 | 877 | 292 |

Peak RSS above the phase start while streaming: 25.1 MB.

Backpressure (64 MiB stream, JS paused for 2 s after the first read):

| Run | Pulled by the engine before the pause | Pulled after the pause |
|---:|---:|---:|
| 1 | 152 KiB | 64 MiB (all) |
| 2 | 88 KiB | 64 MiB (all) |
| 3 | 40 KiB | 64 MiB (all) |
| 4 | 32 KiB | 64 MiB (all) |
| 5 | 360 KiB | 64 MiB (all) |

Peak RSS above the phase start: 131.6 MB.

Streaming upload: **not supported** (`NotSupportedError: ReadableStream
uploading is not supported`).

Timer: the page was cross-origin isolated, but `performance.now()` still had
a resolution of 1 ms. Per-call medians and percentiles are therefore
quantized; only means over many calls are used above.

Raw data: [results/](results/).

## Reading the numbers

- **Custom-scheme fetch is the binary channel on WebKitGTK (VERIFIED).**
  For 1 MiB and more it is faster than base64 messages in both directions:
  upload about 1 GiB/s against 165 MiB/s, download about 405 MiB/s against
  260 MiB/s. Up to 64 KiB, base64 messages are as fast or faster
  (0.06–0.3 ms per call), so small payloads can stay on the message
  channel.
- **Download is slower than upload** (about 405 vs 1,000 MiB/s). Response
  bodies pass from the UI process to the web process in chunks. JS sees
  about 10 KiB per read whatever the native read size, and the native read
  size had no measurable effect. **Cause UNVERIFIED.**
- **No backpressure from JS to the native stream (VERIFIED for 2.54.3).**
  While JS did not read, the engine still pulled the whole 64 MiB stream
  from the host within 2 s and kept it in memory (131.6 MB peak). A slow
  reader in JS does not slow the native producer. A stream that never ends
  (a log, a serial port) would grow memory without bound. **The runtime
  must implement flow control itself**, for example the credit-based
  scheme the IPC spec plans: the host sends only as much as JS has
  acknowledged.
- **No streaming upload (VERIFIED).** The engine rejects `ReadableStream`
  request bodies. Large uploads must be one body per request, or split
  into chunks by the runtime (several requests, or chunked messages).
- **Memory figures are coarse.** Peaks are per phase and include garbage
  collection from earlier phases; one phase shows a negative value. Only
  the large effects are meaningful: base64 download of 1 MiB (111 MB peak),
  16 MiB transfers (95–143 MB), and the backpressure phase (132 MB).

## Limits

- Linux and WebKitGTK only; Windows and Android parts of E5 are not done.
- The upload path reads the whole body into memory in the host before it
  answers. A streaming reader in the host was not measured.
- JS timing with a 1 ms clock. Native timestamps were not used; E3 uses a
  native clock.
- One machine class, Xvfb, no GPU.
