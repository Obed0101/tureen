Page timer resolution: 1 ms, crossOriginIsolated: False.

Runs: 30 (each row: median of per-run values, then min and max across runs).

| Metric | Median | Min | Max | Runs |
|---|---|---|---|---|
| Round trip, 64 B JSON, 10k sequential, per call p50 (n=10000) | 0 ms | 0 | 0 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p95 (n=10000) | 1 ms | 1 | 1 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p99 (n=10000) | 1 ms | 1 | 1 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p50 (n=100) | 0.2 ms | 0.14 | 0.24 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p95 (n=100) | 0.265 ms | 0.2 | 0.41 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p99 (n=100) | 0.32 ms | 0.21 | 1.04 | 30 |
| Cancellation, cancel message to native handler stop p50 (n=30) | 0.2635 ms | 0.185 | 0.431 | 30 |
| Cancellation, cancel message to native handler stop p95 (n=30) | 0.625 ms | 0.33 | 6.507 | 30 |
| Cancellation, cancel message to native handler stop p99 (n=30) | 0.703 ms | 0.413 | 8.139 | 30 |
| JSON throughput, 1 KB, 64 in flight | 18034 calls/s | 12407 | 23175 | 30 |
| Binary native → JS, 100 MB stream | 159 MB/s | 104 | 210 | 30 |
| Binary JS → native, 100 × 1 MB | 452.5 MB/s | 340 | 645 | 30 |
| Backpressure: RSS growth, 64 MiB slow consumer | 0 KiB | 0 | 144 | 30 |
| Event → acknowledgement, native clock p50 (5 windows) | 2.6465 ms | 1.283 | 3.23 | 30 |
| Event → acknowledgement, native clock p95 (5 windows) | 6.383 ms | 3.019 | 10.328 | 30 |
| Event → acknowledgement, native clock p99 (5 windows) | 10.8335 ms | 5.294 | 19.902 | 30 |
| Event fan-out drops (sum over windows) | 0 events | 0 | 0 | 30 |
