# E5 Linux summary

5 of 5 runs completed without error.

Timer: crossOriginIsolated=True, resolution 1 ms

| Transport | Size | Mean ms | Median ms | p99 ms | MiB/s | Peak RSS above start MB |
|---|---:|---:|---:|---:|---:|---:|
| up.fetch | 1 KiB | 0.090 | 0.000 | 1.000 | 10.9 | 21.5 |
| up.message_b64 | 1 KiB | 0.063 | 0.000 | 1.000 | 15.4 | 2.0 |
| down.fetch | 1 KiB | 0.083 | 0.000 | 1.000 | 11.7 | 1.9 |
| down.message_b64 | 1 KiB | 0.063 | 0.000 | 1.000 | 15.4 | 2.3 |
| up.fetch | 64 KiB | 0.180 | 0.000 | 1.000 | 347.2 | 2.2 |
| up.message_b64 | 64 KiB | 0.555 | 1.000 | 1.000 | 112.6 | 18.0 |
| down.fetch | 64 KiB | 0.220 | 0.000 | 1.000 | 284.1 | 8.0 |
| down.message_b64 | 64 KiB | 0.295 | 0.000 | 1.000 | 211.9 | 26.3 |
| up.fetch | 1 MiB | 1.025 | 1.000 | 2.000 | 975.6 | 12.4 |
| up.message_b64 | 1 MiB | 6.100 | 6.000 | 8.000 | 163.9 | 22.6 |
| down.fetch | 1 MiB | 2.475 | 2.000 | 4.000 | 404.0 | 23.6 |
| down.message_b64 | 1 MiB | 3.700 | 4.000 | 5.000 | 270.3 | 111.5 |
| up.fetch | 16 MiB | 15.375 | 15.000 | 18.000 | 1040.7 | 142.8 |
| up.message_b64 | 16 MiB | 94.875 | 94.000 | 100.000 | 168.6 | -14.6 |
| down.fetch | 16 MiB | 39.125 | 38.000 | 43.000 | 408.9 | 116.9 |
| down.message_b64 | 16 MiB | 62.250 | 57.000 | 78.000 | 257.0 | 95.5 |

Streamed response, 256 MiB, unknown length:

| Read size (native) | Reads in JS | ms | MiB/s |
|---:|---:|---:|---:|
| 16384 | 25380 | 953 | 269 |
| 65536 | 26168 | 878 | 292 |
| 1048576 | 26045 | 877 | 292 |

Peak tree RSS above start during the stream phase: 25.1 MB

Backpressure (64 MiB stream, JS pauses 2 s after the first read): pulled at pause [155648, 90112, 40960, 32768, 368640], after pause [67108864, 67108864, 67108864, 67108864, 67108864]
Peak tree RSS above start during that phase: 131.6 MB

Streaming upload (ReadableStream request body): {'supported': False, 'error': 'NotSupportedError: ReadableStream uploading is not supported'}
