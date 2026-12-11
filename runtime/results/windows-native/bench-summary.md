Page timer resolution: 0.1 ms, crossOriginIsolated: False.

Runs: 30 (each row: median of per-run values, then min and max across runs).

| Metric | Median | Min | Max | Runs |
|---|---|---|---|---|
| Round trip, 64 B JSON, 10k sequential, per call p50 (n=10000) | 0.1 ms | 0.1 | 0.1 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p95 (n=10000) | 0.2 ms | 0.2 | 0.2 | 30 |
| Round trip, 64 B JSON, 10k sequential, per call p99 (n=10000) | 0.2 ms | 0.2 | 0.3 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p50 (n=100) | 0.089 ms | 0.088 | 0.09 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p95 (n=100) | 0.098 ms | 0.094 | 0.123 | 30 |
| Round trip, 64 B JSON, mean of 100-call batches p99 (n=100) | 0.105 ms | 0.1 | 0.189 | 30 |
| Cancellation, cancel message to native handler stop p50 (n=30) | 1.1795 ms | 1.17 | 1.206 | 30 |
| Cancellation, cancel message to native handler stop p95 (n=30) | 1.2145 ms | 1.191 | 1.685 | 30 |
| Cancellation, cancel message to native handler stop p99 (n=30) | 1.3025 ms | 1.192 | 2.102 | 30 |
| JSON throughput, 1 KB, 64 in flight | 19484.5 calls/s | 18584 | 19835 | 30 |
| Binary native → JS, 100 MB stream | 34 MB/s | 32 | 35 | 30 |
| Binary JS → native, 100 × 1 MB | 41 MB/s | 37 | 42 | 30 |
| Backpressure: RSS growth, 64 MiB slow consumer | 0 KiB | 0 | 336 | 30 |
| Event → acknowledgement, native clock p50 (5 windows) | 4.0615 ms | 3.9 | 5.733 | 30 |
| Event → acknowledgement, native clock p95 (5 windows) | 7.813 ms | 7.439 | 11.21 | 30 |
| Event → acknowledgement, native clock p99 (5 windows) | 9.9795 ms | 8.746 | 13.257 | 30 |
| Event fan-out drops (sum over windows) | 0 events | 0 | 0 | 30 |
