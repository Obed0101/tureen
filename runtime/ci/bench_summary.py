#!/usr/bin/env python3
"""Summarize selftest-bench-*.json into a Markdown table: for each metric
the median across process runs, with min and max of the per-run values."""
import glob, json, statistics, sys

res = sys.argv[1]
runs = []
for path in sorted(glob.glob(f"{res}/selftest-bench-*.json")):
    r = json.load(open(path))
    if r.get("ok"):
        runs.append(r["bench"])
if not runs:
    sys.exit("no successful bench runs")

def row(name, values, unit):
    values = [v for v in values if v is not None]
    med = statistics.median(values)
    return f"| {name} | {med:g} {unit} | {min(values):g} | {max(values):g} | {len(values)} |"

lines = [f"Runs: {len(runs)} (each row: median of per-run values, then min and max across runs).", "",
         "| Metric | Median | Min | Max | Runs |", "|---|---|---|---|---|"]
t = runs[0]["timer"]
lines[0:0] = [f"Page timer resolution: {t['resolutionMs']} ms, crossOriginIsolated: {t['crossOriginIsolated']}.", ""]
for case, label in (("roundTrip64B", "Round trip, 64 B JSON, 10k sequential, per call"),
                    ("roundTrip64BBatchMean", "Round trip, 64 B JSON, mean of 100-call batches"),
                    ("cancellation", "Cancellation, cancel message to native handler stop")):
    for p in ("p50", "p95", "p99"):
        lines.append(row(f"{label} {p} (n={runs[0][case]['n']})", [r[case][p] for r in runs], "ms"))
lines.append(row("JSON throughput, 1 KB, 64 in flight", [r["jsonThroughput1KB"]["callsPerSec"] for r in runs], "calls/s"))
lines.append(row("Binary native → JS, 100 MB stream", [r["binaryNativeToJs"]["mbPerSec"] for r in runs], "MB/s"))
lines.append(row("Binary JS → native, 100 × 1 MB", [r["binaryJsToNative"]["mbPerSec"] for r in runs], "MB/s"))
lines.append(row("Backpressure: RSS growth, 64 MiB slow consumer", [r["backpressure"]["growthKiB"] for r in runs], "KiB"))
for p in ("p50", "p95", "p99"):
    lines.append(row(f"Event → acknowledgement, native clock {p} (5 windows)", [r["fanOut"]["ackRoundTripMs"][p] for r in runs], "ms"))
lines.append(row("Event fan-out drops (sum over windows)", [sum(r["fanOut"]["gaps"]) +
                 sum(r["fanOut"]["sentPerWindow"] - x for x in r["fanOut"]["received"]) for r in runs], "events"))
print("\n".join(lines))
json.dump(runs, open(f"{res}/bench-runs.json", "w"), indent=1)
