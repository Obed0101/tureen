# E3 Linux summary

3 runs.

- run 1: exit 0, 35.72 s, page error: None, calls settled twice: 0
- run 2: exit 0, 35.42 s, page error: None, calls settled twice: 0
- run 3: exit 0, 35.57 s, page error: None, calls settled twice: 0

Round trip, sequential echo calls, native clock (µs):

| n | mean | p50 | p95 | p99 | max |
|---:|---:|---:|---:|---:|---:|
| 1999 | 70.5 | 59.9 | 93.7 | 148.4 | 3308.5 |

Bursts of 10,000 concurrent calls:

| Burst | Limit | Wall ms | OK | E_LIMIT | Other | Host max in flight |
|---|---:|---:|---:|---:|---:|---:|
| burst_default_limit (sleep 20 ms) | 1024 | 96 | 3669 | 6331 | 0 | 1024 |
| burst_10k (sleep 20 ms) | 16384 | 102 | 10000 | 0 | 0 | 4827 |
| burst_echo_10k (echo 0 ms) | 16384 | 95 | 10000 | 0 | 0 | 0 |

Cancellation (1,000 timer calls of 2 s and 64 blocking calls of 200 ms; every second one aborted after 100 ms):

- aborted 532, abort→reject 13.0 ms; sleep {'ok': 500, 'E_CANCELLED': 500}; spin {'ok': 32, 'E_CANCELLED': 32}; host: {'cancelled_by_js': 532, 'observed_cancel': 32, 'dropped_late': 32}, calls alive after: 0
- aborted 532, abort→reject 9.0 ms; sleep {'ok': 500, 'E_CANCELLED': 500}; spin {'ok': 32, 'E_CANCELLED': 32}; host: {'cancelled_by_js': 532, 'observed_cancel': 32, 'dropped_late': 32}, calls alive after: 0
- aborted 532, abort→reject 4.0 ms; sleep {'ok': 500, 'E_CANCELLED': 500}; spin {'ok': 32, 'E_CANCELLED': 32}; host: {'cancelled_by_js': 532, 'observed_cancel': 32, 'dropped_late': 32}, calls alive after: 0

Credit-limited stream, 256 MiB:

| Chunk | Window | ms | MiB/s |
|---:|---:|---:|---:|
| 65536 | 4 | 1141 | 224 |
| 65536 | 16 | 900 | 284 |
| 1048576 | 4 | 742 | 345 |

Pause 2 s after the first chunk (window 4): [({'produced': 4, 'acked': 0, 'max_ahead': 4}, {'produced': 4, 'acked': 0, 'max_ahead': 4}), ({'produced': 4, 'acked': 0, 'max_ahead': 4}, {'produced': 4, 'acked': 0, 'max_ahead': 4}), ({'produced': 4, 'acked': 0, 'max_ahead': 4}, {'produced': 4, 'acked': 0, 'max_ahead': 4})]

Stream cancel after 100 chunks: [{'read_before_cancel': 100, 'cancelled_outstanding': 0}, {'read_before_cancel': 100, 'cancelled_outstanding': 1}, {'read_before_cancel': 100, 'cancelled_outstanding': 1}]

Request beyond the credit window: [{'first_ok': True, 'beyond_ok': False}, {'first_ok': True, 'beyond_ok': False}, {'first_ok': True, 'beyond_ok': False}]

Duplicate id and unknown op: {'first': '1first', 'second': '0E_INVALID_ARGUMENT', 'unknown': 'E_UNSUPPORTED'}

Navigation with calls in flight (host counters 1.5 s after the new page loaded):

- cancelled_on_nav 508, calls_alive 0, streams_alive 0, jobs_alive 0
- cancelled_on_nav 508, calls_alive 0, streams_alive 0, jobs_alive 0
- cancelled_on_nav 508, calls_alive 0, streams_alive 0, jobs_alive 0

Window cycles (each closes with ~1,000 calls and a stream in flight):

| Run | Cycles | RSS first KiB | RSS last KiB | Child processes first/last | Final calls/windows/streams/jobs alive | Cancelled on close | Late completions dropped |
|---:|---:|---:|---:|---|---|---:|---:|
| 1 | 50 | 173964 | 173960 | 1/1 | 0/0/0/0 | 47778 | 837 |
| 2 | 50 | 159756 | 165404 | 1/1 | 0/0/0/0 | 47812 | 839 |
| 3 | 50 | 163460 | 171184 | 1/1 | 0/0/0/0 | 47791 | 838 |

RSS by cycle (run 1, KiB): [173964, 172848, 173352, 173520, 173660, 173888, 174036, 174164, 174356, 174552, 174660, 174860, 175016, 175184, 175292, 175472, 175588, 175552, 175748, 175976, 176180, 176260, 176408, 176664, 176872, 177008, 177060, 177384, 177440, 177568, 177428, 178004, 178144, 178352, 178472, 178560, 178748, 178948, 179168, 173220, 173428, 173616, 173820, 173872, 173300, 173404, 173604, 173728, 173960, 173960]

AddressSanitizer run: exit 1, final {'calls_alive': 0, 'windows_alive': 0, 'streams_alive': 0, 'jobs_alive': 0, 'observed_cancel': 194, 'dropped_late': 199, 'cancelled_by_js': 531, 'cancelled_on_close': 9368, 'cancelled_on_nav': 508, 'limit_rejects': 0, 'dup_rejects': 1, 'unknown_rejects': 1, 'credit_violations': 1, 'chunks_dropped_closed': 45, 'max_inflight': 991, 'rss_kb': 593088}
ASan errors: []; leak reports 245

| Leak kind and innermost host function | Reports | Bytes | First library frames |
|---|---:|---:|---|
| Indirect via main | 111 | 120180 | libfontconfig.so.1 (100), libdbus-1.so.3 (9), libGLX_mesa.so.0 (2) |
| Indirect via (no host frame) | 108 | 8420 | libfontconfig.so.1 (108) |
| Direct via main | 24 | 4276 | libjavascriptcoregtk-4.1.so.0 (15), libdbus-1.so.3 (4), libGLX_mesa.so.0 (3), libfontconfig.so.1 (2) |
| Direct via (no host frame) | 2 | 1792 | libfontconfig.so.1 (2) |
