#!/usr/bin/env python3
"""Summarize the hardening-bench stage of linux.sh into a Markdown table.

usage: hardening_cost.py <dir> <host-facts-file>

<dir> holds one subdirectory per build, "on" and "off" (TUREEN_HARDENING=ON and
OFF). Each has:
  sizes.txt          lines "<binary> <stripped bytes>"
  time-hello-N.txt   `/usr/bin/time -v` output of hello self-test run N
  bench/             selftest-bench-N.json of the IPC benchmark runs
  tureen-hardening.txt  what the build applied
The table is printed on standard output. Each row is the median over runs and
the relative difference (ON - OFF) / OFF."""
import glob, json, re, statistics, sys


def read_sizes(d):
    out = {}
    for line in open(f"{d}/sizes.txt"):
        name, size = line.split()
        out[name] = float(size)
    return out


def wall_seconds(text):
    m = re.search(r"Elapsed \(wall clock\) time \(h:mm:ss or m:ss\): ([0-9:.]+)", text)
    if not m:
        return None
    secs = 0.0
    for part in m.group(1).split(":"):
        secs = secs * 60 + float(part)
    return secs


def read_times(d):
    wall, rss = [], []
    for path in sorted(glob.glob(f"{d}/time-hello-*.txt")):
        text = open(path).read()
        w = wall_seconds(text)
        m = re.search(r"Maximum resident set size \(kbytes\): (\d+)", text)
        if w is not None and m:
            wall.append(w)
            rss.append(float(m.group(1)))
    return wall, rss


def read_bench(d):
    runs = []
    for path in sorted(glob.glob(f"{d}/bench/selftest-bench-*.json")):
        r = json.load(open(path))
        if r.get("ok"):
            runs.append(r["bench"])
    return runs


def med(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def cell(v, unit):
    return "n/a" if v is None else f"{v:,.4g} {unit}".strip() if abs(v) < 1000 else f"{v:,.0f} {unit}".strip()


def row(name, on, off, unit):
    if on is None or off is None or off == 0:
        rel = "n/a"
    else:
        rel = f"{(on - off) / off * 100:+.1f}%"
    return f"| {name} | {cell(on, unit)} | {cell(off, unit)} | {rel} |"


def main():
    root, host = sys.argv[1], sys.argv[2]
    d = {k: f"{root}/{k}" for k in ("on", "off")}
    sizes = {k: read_sizes(d[k]) for k in d}
    times = {k: read_times(d[k]) for k in d}
    bench = {k: read_bench(d[k]) for k in d}
    rows = []
    for name in ("tureen-hello", "tureen-runtime", "tureen"):
        rows.append(row(f"Stripped size, {name}", sizes["on"].get(name), sizes["off"].get(name), "B"))
    rows.append(row("Hello self-test, wall time", med(times["on"][0]), med(times["off"][0]), "s"))
    rows.append(row("Hello self-test, maximum RSS", med(times["on"][1]), med(times["off"][1]), "KiB"))
    metrics = (
        ("Round trip 64 B p50", lambda r: r["roundTrip64B"]["p50"], "ms"),
        ("Round trip 64 B p95", lambda r: r["roundTrip64B"]["p95"], "ms"),
        ("Round trip 64 B p99", lambda r: r["roundTrip64B"]["p99"], "ms"),
        ("Batch mean round trip 64 B", lambda r: r["roundTrip64BBatchMean"]["p50"], "ms"),
        ("JSON throughput 1 KB", lambda r: r["jsonThroughput1KB"]["callsPerSec"], "calls/s"),
        ("Binary native to JS", lambda r: r["binaryNativeToJs"]["mbPerSec"], "MB/s"),
        ("Binary JS to native", lambda r: r["binaryJsToNative"]["mbPerSec"], "MB/s"),
        ("Event acknowledgement p50", lambda r: r["fanOut"]["ackRoundTripMs"]["p50"], "ms"),
    )
    for name, get, unit in metrics:
        rows.append(row(f"IPC benchmark: {name}", med([get(r) for r in bench["on"]]),
                        med([get(r) for r in bench["off"]]), unit))
    print("# Layer 0 hardening cost")
    print()
    print("ON is the current build (TUREEN_HARDENING=ON). OFF is the build from before "
          "`cmake/Hardening.cmake` (stack protector, FORTIFY_SOURCE and `_GLIBCXX_ASSERTIONS` only). "
          "Both are Release builds with GCC. The relative difference is (ON - OFF) / OFF; "
          "for sizes, time and memory, a positive value is a cost.")
    print()
    print(f"Runs per build: hello self-test {len(times['on'][0])} (ON) and {len(times['off'][0])} (OFF), "
          f"IPC benchmark {len(bench['on'])} (ON) and {len(bench['off'])} (OFF). "
          "Runs alternate between the builds. Each cell is the median over runs.")
    print()
    print("| Metric | ON median | OFF median | Relative difference |")
    print("|---|---|---|---|")
    print("\n".join(rows))
    print()
    print("Host:")
    print()
    print("```text")
    print(open(host).read().rstrip())
    print("```")
    print()
    print("Caveat: this is one set of runs on a shared cloud VM. Neighbors, frequency "
          "scaling and the scheduler add noise; differences of a few percent in time or "
          "throughput are within it. Sizes are deterministic. This is **not** a report "
          "under the benchmark methodology (specs/BENCHMARK_METHODOLOGY.md) until "
          "it is repeated on a quiet machine with the required environment record.")
    for k in ("on", "off"):
        print()
        print(f"Build report, {k.upper()} (`tureen-hardening.txt`):")
        print()
        print("```text")
        print(open(f"{d[k]}/tureen-hardening.txt").read().rstrip())
        print("```")


main()
