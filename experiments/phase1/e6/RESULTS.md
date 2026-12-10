# E6 results — IPC serialization (Linux x64, WebKitGTK)

Status: **done on Linux.** Prototype numbers for the IPC encoding decision in
[IPC](../../../specs/core/IPC.md). They are not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13, Xvfb),
  WebKitGTK 2.54.3, run 2026-12-09. Script: [run.sh](run.sh); page:
  [bench.js](bench.js); host: [host.c](host.c).
- Formats: JSON (built-in `JSON`, with binary values carried as base64
  strings), CBOR (cbor-x 1.6.9, `useRecords: false`), and raw bytes
  (binary payload only).
- Transports from page to native host:
  - **message**: WebKit script message handler with reply, the channel E1
    used;
  - **fetch**: `fetch()` POST to `tureen://app/ipc/<format>`; the host
    reads the request body with `webkit_uri_scheme_request_get_http_body`.
    The `tureen` scheme is registered as secure and CORS-enabled. Whether
    fetch also works without that registration was not tested.
- Native decoders (C): yyjson 0.13.0 (reader) for JSON; tinycbor 7.1
  (well-formedness and UTF-8 validation) for CBOR.
- Payloads: `small` call (93 B as JSON); `listing`, 1,000 directory
  entries; `floats`, 10,000 doubles; `blob`, 1 MiB of random bytes.
- JS timings loop each operation for at least 200 ms, because the engine
  coarsens `performance.now()`. 5 runs; medians shown.

## Results

Times in µs.

| Payload | Format | Wire bytes | JS encode | JS decode | Message round trip | Fetch round trip |
|---|---|---:|---:|---:|---:|---:|
| small | JSON | 93 | 0.7 | 1.0 | **50.7** | 78.5 |
| small | CBOR | 79 | 0.3 | 0.8 | 355.2 ✗ | 75.2 |
| listing | JSON | 79,646 | 341 | 704 | 683 | 639 |
| listing | CBOR | 57,804 | 93 | 463 | 198,400 ✗ | **385** |
| floats | JSON | 181,739 | 1,058 | 1,143 | 1,786 | 1,550 |
| floats | CBOR | 90,020 | 67 | 46 | 330,600 ✗ | **332** |
| blob | JSON (base64) | 1,398,143 | 797 | 161 | 3,846 | 3,061 |
| blob | CBOR | 1,048,598 | 226 | 0.4 | 5,314,800 ✗ | 1,255 |
| blob | raw | 1,048,576 | 0.1 | 0.1 | 5,350,800 ✗ | **787** |

✗ = the native side did not receive bytes (see below). Every fetch call
decoded correctly.

Native decode time in the host, fetch transport (µs): `listing` yyjson 26.5,
tinycbor 140.5; `floats` yyjson 112.2, tinycbor 100.9; `blob` yyjson (base64
string) 236.3, tinycbor 0.7.

Decoder size:

| Decoder | Size |
|---|---|
| JSON in JS | 0 (built in) |
| cbor-x decode only, JS | 30,269 B minified, 10,156 B brotli |
| yyjson reader, C, `-Os` | 96,324 B text |
| tinycbor parser + validation, C, `-Os` | 9,851 B text |

Raw data: [results/](results/).

## Reading the numbers

- **Script messages cannot carry binary on WebKitGTK (VERIFIED, 2.54.3).**
  A `Uint8Array` posted to a script message handler arrives in the UI
  process as a plain object, not a typed array or `ArrayBuffer`. The bytes
  cannot be read directly, and 1 MiB takes about 5.3 s per round trip.
  Binary data, and CBOR, must not use this channel on Linux.
- **Custom-scheme fetch bodies carry binary well (VERIFIED).** 1 MiB of raw
  bytes makes the round trip in 0.79 ms. That is about 4× faster than
  base64 in JSON, and the bytes arrive intact. This is the candidate binary
  channel for Linux; E5 tests it further (streaming, backpressure, large
  bodies).
- **Small calls are fastest as JSON script messages:** 51 µs against 75–79 µs
  for fetch. JSON costs no decoder in JS.
- **Large structured payloads favor CBOR over fetch:** about 1.7× faster
  for the listing and 4.7× for the floats, mostly because `JSON.stringify` and
  `JSON.parse` are slow on numbers in this engine. CBOR is also 27–50%
  smaller on the wire. The native C decoder is not the bottleneck either
  way. tinycbor with UTF-8 validation was slower than yyjson on string-heavy
  data, but its code is 10× smaller.
- **Candidate design (pending ADR; IPC is a security-sensitive spec, so the
  change goes through maintainer review):** JSON over the script
  message channel for ordinary calls and events; raw bytes over
  custom-scheme request and response bodies for binary payloads. Large
  structured results may use CBOR over the same body channel. This keeps a
  10 KB (brotli) JS decoder optional rather than mandatory. It must be
  checked on WebView2 and WKWebView, whose message channels behave
  differently (no evidence yet).

## Limits

- Linux and WebKitGTK only. One machine class.
- The message-channel native time includes converting the JS value to a C
  string (`jsc_value_to_string`), so it is not comparable with the fetch
  column.
- The CBOR encoder in JS returns a view on a reused buffer. Fetch sends
  only the view's bytes, but a structured clone may copy the whole buffer;
  this affects only the failed message-channel rows.
- Run 1 (not kept) used only the message channel; it showed the binary
  failure that led to adding the fetch transport.
