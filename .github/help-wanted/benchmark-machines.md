---
title: "Help wanted: repeat the Tureen versus Tauri benchmark on more machines"
labels: "help wanted, needs-hardware, benchmark, platform/linux"
---

The only comparison so far is one `hello` app on one Linux VM
([report](../../benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md)).
One machine says little: CPU, disk, filesystem, distribution and WebKitGTK
version can all change the result, in either direction. This task repeats
the registered protocol on other Linux x64 machines, ideally a physical
desktop or laptop with a fixed power mode.

Windows and macOS comparisons are **not implemented**: the measurement
driver is Linux only. A port of
[`build-linux.sh`](../../benchmarks/hello/build-linux.sh) and
[`measure.py`](../../benchmarks/hello/measure.py) to those systems, following the
[methodology](../../specs/BENCHMARK_METHODOLOGY.md), is a welcome separate
contribution.

## What you need

- A **disposable** Debian 13 or Ubuntu 24.04 x64 machine or VM. The run
  installs build packages, Rust and the Tauri CLI. The ten-project storage
  series needs at least 25 GB of free disk space; the driver stops early
  when less than 4 GiB would remain.
- Several hours. Close other applications and keep the machine plugged in.

## Commands

From the repository root, as in the report's
[reproduce section](../../benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md#reproduce):

```sh
git clone https://github.com/Obed0101/tureen.git && cd tureen
export WORK=$(mktemp -d) RES=$PWD/benchmarks/results/raw
export STAGES=compare BENCH_RUNS=30 CARGO_BUILD_JOBS=3
runtime/ci/linux.sh
python3 benchmarks/hello/summary.py "$RES" --runs 30 > "$RES/summary.json"
```

Follow the [protocol](../../benchmarks/hello/protocol.md): use a fresh
`WORK` and `RES` for each run and do not merge files from separate runs.

## Expected evidence

- `summary.json` and the evidence set listed in the report: `probe.txt`,
  `machine.txt`, tool versions, `compilerless.json`, the resolved Cargo
  lock and the per-profile `*.jsonl` files.
- Machine description: CPU model, cores, RAM, disk type, filesystem,
  distribution, kernel, WebKitGTK version, physical or virtual, power mode.
- Any deviation from the protocol, stated plainly. Results that favor
  Tauri are as valuable as results that favor Tureen.

## Where to put it

Open an issue with the **Platform test result** form, attach `summary.json`
and the machine description, and link a downloadable archive of the raw
files (raw samples belong in release assets, not in Git). Remove user names,
host names and local paths. A maintainer or you can then add a dated report
under `benchmarks/results/` in the same format as the existing one.
