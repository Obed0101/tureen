# E7 results — asset pack compression (Linux x64)

Status: **done on Linux.** The codec choice for `assets.pack` in
[RUNTIME_DISTRIBUTION](../../../specs/core/RUNTIME_DISTRIBUTION.md#asset-packing).
These are prototype numbers for a design decision, not a Tureen benchmark.

## Setup

- Same disposable builder class as E1 (4 vCPU, 8 GB, Debian 13), run
  2026-12-09. Script: [run.sh](run.sh); compression: [prepare.py](prepare.py);
  decoding: [bench.c](bench.c); engine check: [encoding.c](encoding.c).
- Inputs: production builds from create-vite 9.4.0 / Vite 8.4.2 on Node
  24.23.0. There are four templates (`vanilla-ts`, `react-ts`, `vue-ts`,
  `svelte-ts`) and a `heavy` app: the React template plus echarts, three,
  marked and date-fns imported whole, giving one 2.2 MB JS chunk. It
  approximates the `heavy` reference app in
  [BENCHMARK_METHODOLOGY](../../../specs/BENCHMARK_METHODOLOGY.md#reference-apps).
- Each file is compressed on its own, as the spec plans. Already-compressed
  formats (PNG and similar) are stored as is, and so is any file a codec
  does not shrink. Encoders: the zstd 1.5.7 and brotli 1.1.0 command-line
  tools, and Python gzip.
- Decoders are built from source (zstd 1.5.7, brotli 1.1.0, zlib 1.3.1;
  tarball SHA-256 in [results/decoder_sources.json](results/decoder_sources.json)),
  decoder files only, `-Os`, section GC, stripped. "zstd-small" adds zstd's
  documented size switches (`HUF_FORCE_DECOMPRESS_X1`,
  `ZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT`, `ZSTD_NO_INLINE`,
  `ZSTD_STRIP_ERROR_STRINGS`, no assembly).
- Decode time: decoding every file of the app into memory on one core,
  median of 30 iterations.

## Results

Pack size in KiB (ratio to uncompressed):

| App | none | gzip-9 | br-5 | br-11 | zstd-3 | zstd-19 | solid zstd-19 |
|---|---:|---:|---:|---:|---:|---:|---:|
| vanilla-ts | 44.3 | 21.5 (0.49) | 20.8 (0.47) | 20.1 (0.45) | 21.6 (0.49) | 21.2 (0.48) | 20.8 |
| react-ts | 260.7 | 88.4 (0.34) | 84.2 (0.32) | 77.8 (0.30) | 90.5 (0.35) | 81.6 (0.31) | 81.4 |
| vue-ts | 105.4 | 45.0 (0.43) | 43.8 (0.42) | 41.6 (0.39) | 46.1 (0.44) | 43.5 (0.41) | 43.5 |
| svelte-ts | 77.3 | 34.4 (0.44) | 33.4 (0.43) | 31.7 (0.41) | 35.3 (0.46) | 33.5 (0.43) | 33.3 |
| heavy | 2215.2 | 662.9 (0.30) | 619.7 (0.28) | 543.8 (0.25) | 681.0 (0.31) | 567.8 (0.26) | 567.8 |

Decode time for the whole app, ms (median):

| App | gzip-9 | br-5 | br-11 | zstd-19 | zstd-19, small decoder |
|---|---:|---:|---:|---:|---:|
| react-ts | 0.77 | 0.51 | 0.66 | 0.24 | 0.48 |
| heavy | 6.58 | 4.12 | 4.98 | 2.16 | 4.42 |

Decoder cost (x86_64, bytes added to a program; xz of the whole program):

| Decoder | Added KiB | Program xz KiB |
|---|---:|---:|
| gzip (zlib inflate) | 20.0 | 18.5 |
| brotli | 156.1 | 67.9 |
| zstd | 92.0 | 34.3 |
| zstd-small | 28.0 | 17.2 |

The no-decoder baseline program is 14.2 KiB. Compression time for `heavy`:
brotli-11 3.2 s, zstd-19 0.75 s. Raw data: [results/](results/).

WebKitGTK 2.54.3 and `Content-Encoding` on custom-scheme responses (set with
`webkit_uri_scheme_response_set_http_headers`):

| Encoding | Page ran |
|---|---|
| identity | yes |
| gzip | **no** |
| br | **no** |
| zstd | **no** |
| control: br body, no header | no (as expected) |

## Reading the numbers

- **WebKitGTK does not decode `Content-Encoding` on custom-scheme bodies
  (VERIFIED for 2.54.3).** The runtime must decompress before handing
  bytes to the engine, at least on Linux. This removes brotli's main
  advantage, which is that browsers can decode it natively. WebView2 and
  WKWebView behavior is **no evidence** and needs E7 rechecked on those
  hosts.
- **Ratio:** brotli-11 is the smallest; zstd-19 is 4–6% larger on every
  app. Compressing each file separately costs little against a solid
  archive (0–2%), because Vite emits few, large files.
- **Decoder size:** brotli's decoder is the largest (156 KiB, mostly its
  built-in dictionary). zstd-small adds 28 KiB, close to zlib's 20 KiB.
- **Decode time** is small for every codec: under 7 ms for a 2.2 MB app. The
  full zstd decoder is about 2× faster than brotli and zstd-small.
- **Recommendation (pending ADR): zstd, level 19, per file, with the
  size-optimized decoder.** It is within 6% of brotli-11 on size, its
  decoder is 5.5× smaller than brotli's, and it decodes a 2.2 MB app in
  4.4 ms. Store files that zstd does not shrink. Revisit if WebView2 or
  WKWebView turn out to decode brotli from custom schemes. Even then,
  WebKitGTK still needs an in-process decoder.

## Limits

- One machine class, x86_64 only; ARM decode speed not measured.
- Decoder sizes are for the C reference libraries. Pure-Rust (`ruzstd`,
  `brotli-decompressor`) and Zig standard-library (`std.compress.zstd`)
  decoders were not measured; E4 can measure them inside the real runtime
  binary.
- `heavy` is synthetic in composition (whole libraries imported), but the
  bytes are real library code.
- No dictionary training was tried. A per-framework zstd dictionary could
  help small apps and is left for later.
