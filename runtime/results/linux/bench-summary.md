Page timer resolution: 1 ms, crossOriginIsolated: True.

Runs: 30 (each row: median of per-run values, then min and max across runs).

| Metric | Median | Min | Max | Runs |
|---|---|---|---|---|
| Round trip, 64 B JSON, 10k sequential, per call p50 (n=10000) | 0 ms | 0 | 0 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p95 (n=10000) | 1 ms | 1 | 1 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p99 (n=10000) | 1 ms | 1 | 1 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p50 (n=100) | 0.05 ms | 0.05 | 0.07 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p95 (n=100) | 0.07 ms | 0.06 | 0.09 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p99 (n=100) | 0.08 ms | 0.06 | 0.12 | 30 |
| Cancellation, cancel message to native handler stop p50 (n=30) | 0.079 ms | 0.041 | 0.094 | 30 |
| Cancellation, cancel message to native handler stop p95 (n=30) | 0.129 ms | 0.1 | 0.2 | 30 |
| Cancellation, cancel message to native handler stop p99 (n=30) | 0.1385 ms | 0.115 | 1.664 | 30 |
| JSON throughput, 1 KB, 64 in flight | 56417.5 calls/s | 46189 | 58140 | 30 |
| Binary native → JS, 100 MB stream | 216 MB/s | 166 | 223 | 30 |
| Binary JS → native, 100 × 1 MB | 939 MB/s | 599 | 971 | 30 |
| Backpressure: RSS growth, 64 MiB slow consumer | 100 KiB | 0 | 240 | 30 |
| Event → acknowledgement, native clock p50 (5 windows) | 0.266 ms | 0.26 | 0.32 | 30 |
| Event → acknowledgement, native clock p95 (5 windows) | 0.3785 ms | 0.366 | 0.474 | 30 |
| Event → acknowledgement, native clock p99 (5 windows) | 0.461 ms | 0.44 | 1.836 | 30 |
| Event fan-out drops (sum over windows) | 0 events | 0 | 0 | 30 |
