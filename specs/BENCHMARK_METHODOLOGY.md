# Benchmark Methodology

Status: **Draft** (Phase 0). No benchmark has been run. This document fixes
the method **before** measuring so results cannot be tuned after the fact.
Every comparative claim in Tureen's documentation must link to a published
result produced by this method.

## Principles

1. **Same app, same machine, same day.** Each framework implements the same
   reference apps with the same frontend bundle; only the host differs.
2. **Fair competitors.** Tauri and others are configured the way their docs
   recommend for production, and additionally in an **optimized** setup
   suggested by their maintainers or community where relevant (for example
   shared `CARGO_TARGET_DIR`, `sccache`, size-optimized release profiles).
   Worst-case-only comparisons are not published.
3. **Pre-registered metrics and thresholds.** Metrics, sample sizes and
   pass/fail thresholds are committed before the run.
4. **Raw data published.** Scripts, raw samples, machine descriptions and
   versions are published with every report. Results that do not favor
   Tureen are published the same way.
5. **Statistics.** Report median, p95, min/max and sample count; at least 30
   runs for timing metrics after warm-up; bootstrap 95% confidence intervals
   for differences.

## Reference apps

| App | Purpose |
|---|---|
| `hello` | Empty window with a static page; measures host overhead |
| `todo` | Small framework app (Svelte or Vue) with `store` and `dialog` |
| `files` | File browser using `fs`, `dialog`, drag-and-drop; stresses IPC |
| `stream` | Binary streaming (100 MB file read, chunked) |
| `heavy` | 5 MB JS bundle, many routes, charts; startup under realistic load |
| `multi` | 5 windows sharing events |

Frameworks compared: Tureen, Tauri 2.x (current), Electron (current), and
where feasible Wails v3, Neutralinojs and Electrobun.

## Reference machines

| Platform | Machine class (examples) |
|---|---|
| macOS | Apple silicon laptop, 16 GB |
| Windows | x64 laptop, 16 GB, Windows 11, Evergreen WebView2 |
| Linux | x64 desktop, Ubuntu LTS, WebKitGTK 4.1 |
| Android | Mid-range 2024 device + flagship |
| iOS | Recent iPhone |

Exact models, OS builds and WebView versions are recorded in each report.
Power plugged in, performance mode fixed, background apps closed, network
disabled for runtime metrics.

## Runtime metrics

| Metric | Definition |
|---|---|
| Package size | Installer and installed size; plus runtime binary size alone |
| Cold start | Process launch → first contentful paint (instrumented with a mark in the page and process start timestamp), after cache drop where the OS allows |
| Warm start | Same, second launch |
| Idle memory | Sum of PSS/private working set over the app's process tree (including WebView helper processes) 10 s after load |
| Loaded memory | Same after a scripted workload |
| CPU idle | Average CPU over 60 s idle |
| Energy | Where available (macOS powermetrics, Windows energy estimation) |

## IPC

| Metric | Workload |
|---|---|
| Round-trip latency | 10k sequential small calls (64-byte payload); p50/p95/p99 |
| Throughput (JSON) | Calls/second with 1 KB payloads, 64 in flight |
| Throughput (binary) | MB/s streaming 100 MB from native to JS and JS to native |
| Event fan-out | 1000 events/s to 5 windows; delivery latency and drops |
| Backpressure | Memory growth when JS consumes slower than native produces |
| Cancellation | Time from `AbortSignal` to native stop |

Comparison targets are listed in [IPC](core/IPC.md#comparison-targets).

## Build metrics

| Metric | Definition |
|---|---|
| Clean build time | Fresh clone, dependencies installed, toolchain present, empty caches |
| Clean build with warm global caches | Same, but runtime store / Cargo registry already populated |
| Incremental build | One frontend file changed |
| Native change build | One native plugin file changed (where applicable) |
| Toolchain install size and time | From a clean OS image to first successful build |

## Storage

| Metric | Definition |
|---|---|
| Per-project footprint | Project directory size after first build (excluding `node_modules`, reported separately) |
| Global footprint | Size of global caches (Tureen store; `~/.cargo`, `~/.rustup`; Electron caches) |
| N-project scaling | Footprint for 1, 5, 10, 20 projects on different minor versions of the framework |
| After GC | Footprint after each tool's recommended cleanup |

Measured with `du` on apparent and allocated sizes, reporting both, on
filesystems with and without reflink support.

## Development loop (extended)

| Metric | Definition |
|---|---|
| CSS change → visible (local) | File write timestamp → pixel change detected by screenshot polling or a paint observer |
| CSS change → visible (LAN device) | Same on a paired phone over reference Wi-Fi |
| TS change → visible | Module change with HMR |
| Full reload time | Level 2 |
| Runtime restart time | Level 3 |
| Reinstall avoided | Fraction of edits in a scripted session that required no reinstall |
| Time to first device | From `tureen pair` to app visible on a new device |
| Multi-device fan-out | 1 change → visible on 3 devices; max and spread |
| Reconnect recovery | Wi-Fi drop of 10 s → session restored |

## Agent workflow (extended)

| Metric | Definition |
|---|---|
| Task success rate | Fixed task set (create, fix bug, add feature, write test) across agents; % completed with tests passing |
| Tool calls and tokens per task | Measured from client logs |
| Wall-clock per task | |
| Evidence sufficiency | Fraction of failing runs where the agent fixed the issue without rerunning to collect more information |

Agent benchmarks are noisy; they are reported with model/client versions and
never used as the sole basis for a claim.

## Reporting

- Reports live in `benchmarks/results/<date>-<topic>.md` with raw data in
  `benchmarks/results/raw/` (raw data published as release assets, not in
  git).
- Every claim in README or docs links to a report.
- A claim is "Tureen is better on X" only if the 95% CI of the difference
  excludes zero and the effect exceeds the pre-registered threshold.
