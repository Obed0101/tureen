# Tureen versus Tauri v2: Linux hello

**VERIFIED on this Linux machine:** median idle memory was 267,012 KiB
PSS for Tureen, 275,802.5 KiB for Tauri default and 273,923 KiB for
Tauri optimized. Tureen met the 1.10× memory limit against both. Its
median first paint took **longer** than both comparators on first and
warm launches. For warm Tureen versus default, the interval for the
median difference includes zero. No startup superiority threshold was
registered.

A separate footprint run completed all ten projects for all three profiles.
The Tureen deb was **219,044 B**. Ten Tureen projects, including tools and
outputs, occupied **6,483,968 allocated bytes**, versus 13,045,080,064
for Tauri default and 2,165,248,000 for Tauri optimized. Both Linux
footprint gates were met. No Windows or macOS comparison follows from this.

## Timing run: 2026-12-10

Same VM and [registered protocol](../hello/protocol.md), source
`f0a20113f1fa5feee8c37e679e519658e6726e5b`. Debian 13, Linux 6.18,
x86-64 AMD EPYC, 4 vCPU, 7,964 MiB RAM, ext2/ext3-family filesystem,
GCC 14.2.0, GTK 3.24.49, WebKitGTK 2.54.3 under Xvfb. Three build
CPUs. Tureen 0.6.0, Tauri 2.13.0, tauri-build 2.8.0, tauri-cli 2.13.0,
rustup 1.28.2, rustc and Cargo 1.100.1. The Cargo lock matched the one
in the benchmark source. Network was isolated during launches. Physical
core exclusivity, fixed power mode and display performance are unverified.

[Machine-readable summary](2026-12-10-hello-linux.json). Repeated cells are
**median / nearest-rank p95 (min–max; n)**. Other numbers are single
observations, not timing distributions. “Missing” means no qualifying
observation. The default storage series stopped at **nine** projects:
11,629,951,502 B apparent / 11,832,573,952 B allocated. The driver refused
to start another native target below its fixed 4 GiB free-space reserve.
It did not fail to build or launch the measured default app.

| Metric | Tureen minimal | Tauri default | Tauri optimized |
|---|---:|---:|---:|
| Clean, empty store (ms) | 88.86 / 95.62 (86.41–100.08; 30) | Missing | Missing |
| Clean, warm global cache (ms) | 87.19 / 92.41 (85.37–92.78; 30) | Missing | Missing |
| Incremental frontend edit (ms) | 86.52 / 89.5 (84.68–90.52; 30) | 16,164.59 / 17,770.81 (15,158.64–17,968.69; 30) | 31,695.95 / 34,205.61 (29,268.48–34,314.94; 30) |
| First launch, uncontrolled cache, FCP (ms) | 247.73 / 304.52 (183.36–385.25; 30) | 217.6 / 478.64 (183.63–549.73; 30) | 220.4 / 250.91 (190.35–405.09; 30) |
| Warm launch, FCP (ms) | 230.98 / 279.65 (177.28–279.67; 30) | 216.58 / 399.56 (176.27–472.6; 30) | 214.19 / 229.99 (180.39–236.21; 30) |
| Idle process-tree PSS (KiB) | 267,012 / 267,675 (261,807–267,730; 30) | 275,802.5 / 276,522 (240,859–276,660; 30) | 273,923 / 274,168 (237,994–274,270; 30) |
| Idle process-tree RSS (KiB) | 423,768 / 424,300 (407,068–424,372; 30) | 434,490 / 434,916 (347,676–434,948; 30) | 433,326 / 433,896 (343,776–433,976; 30) |
| First project’s first build (ms) | 94.2 | 99,040.63 | 88,421.46 |
| Distribution, tar.gz / deb (B) | 273,580 | 3,107,112 | 1,433,844 |
| Matched deb installer (B), timing run only | Missing | 3,107,112 | 1,433,844 |
| Extracted tree, apparent (B) | 658,627 | 11,677,375 | 3,492,983 |
| Extracted tree, allocated (B) | 675,840 | 11,739,136 | 3,555,328 |
| Executable (B) | 653,528 | 11,482,432 | 3,298,040 |
| Ten projects, apparent (B) | 6,051,767 | Missing | 2,105,575,532 |
| Ten projects, allocated (B) | 6,483,968 | Missing | 2,165,338,112 |

## Ratios and thresholds

Ratios use Tureen divided by the named comparator. Brackets are bootstrap
95% intervals for the difference of medians (Tureen minus Tauri, in row
units; 10,000 independent resamples, seed 10). A singleton has no interval.

| Metric | Maximum ratio | Versus default | Versus optimized |
|---|---:|---:|---:|
| Clean, empty store (ms) | None | Missing | Missing |
| Clean, warm global cache (ms) | None | Missing | Missing |
| Incremental frontend edit (ms) | None | 0.0053527; [-16,239.05 to -15,824.92] | 0.0027298; [-32,089.59 to -30,769.75] |
| First launch, uncontrolled cache, FCP (ms) | None | 1.1385; [8.2 to 42.82] | 1.124; [12.6 to 40.66] |
| Warm launch, FCP (ms) | None | 1.0665; [-1.07 to 25.9] | 1.0784; [2.27 to 26.79] |
| Idle process-tree PSS (KiB) | 1.10 | 0.96813; met; [-8,990 to -8,512.5] | 0.97477; met; [-7,062 to -6,637] |
| Idle process-tree RSS (KiB) | None | 0.97532; [-10,882 to -10,546] | 0.97794; [-9,824 to -8,212] |
| First project’s first build (ms) | None | 0.00095112 | 0.0010653 |
| Distribution, tar.gz / deb (B) | 1.10 | 0.08805; met | 0.1908; met |
| Matched deb installer (B) | 1.10 | Missing | Missing |
| Extracted tree, apparent (B) | None | 0.056402 | 0.18856 |
| Extracted tree, allocated (B) | None | 0.057572 | 0.19009 |
| Executable (B) | None | 0.056915 | 0.19816 |
| Ten projects, apparent (B) | 0.20 | Missing | 0.0028742; met |
| Ten projects, allocated (B) | 0.20 | Missing | 0.0029944; met |

## Matched installer and ten-project run: 2026-12-10

This [independent summary](2026-12-10-hello-footprint-linux.json) uses
the measurement driver at `55c9690`, the same VM specification, OS,
toolchains, WebView and Cargo lock as the timing run. All three profiles
were rebuilt together on a fresh VM. The driver measured each project's
actual footprint and reserved that amount plus 1 GiB before starting the
next build. It did not run the edit/launch series. No samples or ratio
operands were pooled across the two runs.

Each size below is a single observation in bytes. The deb is the matched
installer comparison; the Tureen extracted-tree row still describes the
tar.gz payload, not a system installation.

| Metric | Tureen | Tauri default | Tauri optimized | Tureen/default | Tureen/optimized | Limit |
|---|---:|---:|---:|---:|---:|---|
| Distribution (tar.gz / deb) | 273,580 | 3,108,444 | 1,434,618 | 0.088012 | 0.19070 | ≤1.10: both met; different formats |
| Matched installer (deb / deb) | 219,044 | 3,108,444 | 1,434,618 | 0.070467 | 0.15268 | ≤1.10: both met |
| Extracted tree, apparent | 658,627 | 11,676,895 | 3,492,983 | 0.056404 | 0.18856 | None |
| Extracted tree, allocated | 675,840 | 11,739,136 | 3,555,328 | 0.057572 | 0.19009 | None |
| Executable alone | 653,528 | 11,481,952 | 3,298,040 | 0.056918 | 0.19816 | None |
| Ten projects with globals, apparent | 6,051,743 | 12,824,719,054 | 2,105,586,983 | 0.00047188 | 0.0028741 | ≤0.20: both met |
| Ten projects with globals, allocated | 6,483,968 | 13,045,080,064 | 2,165,248,000 | 0.00049704 | 0.0029946 | ≤0.20: both met |

Of the apparent totals, Tureen's project trees contributed 2,748,060 B,
its store 659,163 B and its CLI 2,644,520 B. Tauri default kept
11,947,305,499 B in the projects. Optimized kept 4,188,107 B in the
projects and 1,223,985,321 B in the shared target. Both totals include
the Cargo home (249,138,505 B) and rustup home (628,275,050 B).

## What was measured

Both frameworks used [the same static frontend](../hello/web/) and one
800 × 600 window. Tureen used the prebuilt minimal host; the consumer timed
`tureen build`. Tauri used `cargo tauri build --bundles deb -- --locked`.
Default used one release target per project. Optimized used a shared Cargo
target, opt-level z, LTO, stripping, panic abort and one codegen unit.
Both used the system WebView. The executable and extracted tree sizes do
not include system libraries.

One launch pair and one edit were warm-ups and are excluded. Startup spans
process launch to the page's first-contentful-paint timestamp, not to the
load event or receipt of the message. Caches were not dropped: the first
launch is **not** a cold start. Memory is the sum over the entire process
tree ten seconds after load on the second launch. The gate uses PSS;
RSS can count shared pages more than once.

Clean means fresh project output with tools already installed. Tureen's
empty-store build fetched from a signed local origin. The first native
build is shown separately: one measurement after dependency resolution,
not a 30-run clean-build series. The timed frontend edit included
repackaging. This app has no frontend compilation or `node_modules`.

Ten-project storage is the joint `du` total, including project outputs
and the CLI/store for Tureen, or Cargo and rustup homes plus the shared
target if used for Tauri. It is not the size of ten copies of project
one. This measures one framework version on one filesystem, not a sweep of
minor versions, cleanup policies or reflink behavior.

## Product 1.0 decisions

“Not met” is the acceptance decision when qualifying evidence is missing;
it does not mean a measured value crossed a threshold. The scope is this
`hello` comparison, not all workloads in the
[methodology](../../specs/BENCHMARK_METHODOLOGY.md).

| [Criterion](../../specs/product/PRODUCT.md#success-criteria-for-10) | Decision | Evidence and boundary |
|---|---|---|
| 1. Build without a native compiler on Linux, Windows and macOS | **Not met** | Linux clean root: **met**. An unprivileged client with a prebuilt CLI, loader and libraries, no shell or compiler, fetched two blobs from a signed local origin and packaged two frontend files in a 273,584 B tarball. No native clean-client result on Windows or macOS; cross-packaging is not that test. |
| 2. Packaged size and idle PSS ≤1.10× on every desktop | **Not met** | **Met on Linux** against both profiles for deb bytes and idle PSS. No matched native Windows or macOS package/PSS comparison. |
| 3. Ten-project development storage ≤0.20× both Tauri setups | **Met in the Linux footprint run** | Tureen/default and Tureen/optimized: 0.00049704× and 0.0029946× allocated. Both apparent ratios also met the limit. Raw release publication remains pending. |
| 4. Paired-phone CSS visible in <1 s p95 | **Not met** | [Two Linux windows](../../runtime/results/pairing/linux-static.json): 122.2 ms p95, n=12, same-machine TCP/TLS. This is not a paired phone over Wi-Fi. |
| 5. Agent creates, runs, inspects, tests and fixes through CLI or MCP with automatic evidence | **Met on Linux** | Scripted [CLI](../../runtime/results/linux/agent-task-cli.json) and [MCP](../../runtime/results/linux/agent-task-mcp.json) traces: create, injected fault, error log, failing test, failure evidence, repair through `dev.edit` and passing retest, 20 tool calls each. Two independent MCP SDKs listed the tools ([clients](../../runtime/results/linux/mcp-clients.json)). Scripted clients, not a model success rate; not run on Windows or macOS. |
| 6. Completed, published independent security audit | **Not met** | The [audit scope](../../specs/security/AUDIT_SCOPE.md) is not a published audit report. |

No cold-cache startup, native clean-build timing series, loaded memory,
CPU/energy, or handset measurement was collected. Raw assets have not been
published. These Linux observations do not establish 1.0 readiness.

## Reproduce

On a disposable Debian Linux x64 machine, start with a fresh work and
result directory. The [CI stage](../../runtime/ci/linux.sh) invokes the
[setup](../hello/build-linux.sh), [measurement driver](../hello/measure.py)
and [launch sampler](../hello/launch.py). The
[dependency lock](../hello/src-tauri/Cargo.lock) is tracked.

```sh
export WORK=$(mktemp -d) RES=$PWD/benchmarks/results/raw
export STAGES=compare BENCH_RUNS=30 CARGO_BUILD_JOBS=3
runtime/ci/linux.sh
python3 benchmarks/hello/summary.py "$RES" --runs 30 > "$RES/summary.json"
```

The evidence set consists of `probe.txt`, `machine.txt`, tool versions,
`compilerless.json`, the resolved Cargo lock and the per-profile
`{tureen,default,optimized}[-launch].jsonl` files. Raw samples belong in
release assets, not Git. **No public raw-data release is linked.**

To repeat only the matched installer/storage experiment, set
`COMPARE_FOOTPRINT_ONLY=1` and use new `WORK` and `RES` directories.
