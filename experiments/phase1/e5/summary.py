#!/usr/bin/env python3
"""Summarize E5 runs (medians across runs) as Markdown."""
import glob
import json
import os
import statistics
import sys

R = sys.argv[1]
runs = [json.load(open(f)) for f in sorted(glob.glob(os.path.join(R, "run-*.json")))]
ok = [r for r in runs if r["result"] and not r["result"].get("error")]
print(f"# E5 Linux summary\n\n{len(ok)} of {len(runs)} runs completed without error.\n")
for r in runs:
    if r["result"] and r["result"].get("error"):
        print(f"- error: {r['result']['error'][:300]}")
if not ok:
    sys.exit(0)
med = lambda xs: statistics.median(xs) if xs else float("nan")
t = ok[0]["result"]["timer"]
print(f"Timer: crossOriginIsolated={t['crossOriginIsolated']}, resolution {t['resolution_ms']} ms\n")
print("| Transport | Size | Mean ms | Median ms | p99 ms | MiB/s | Peak RSS above start MB |")
print("|---|---:|---:|---:|---:|---:|---:|")
for key in ok[0]["result"]["runs"]:
    name, n = key.split(":")
    vals = [r["result"]["runs"][key] for r in ok]
    mem = [r["memory"].get(f"{name}:{n}", {}).get("peak_above_start_mb") for r in ok]
    mem = [m for m in mem if m is not None]
    size = int(n)
    label = f"{size // 1024} KiB" if size < 1 << 20 else f"{size >> 20} MiB"
    print(f"| {name} | {label} | {med([v['mean_ms'] for v in vals]):.3f} | {med([v['median_ms'] for v in vals]):.3f} | "
          f"{med([v['p99_ms'] for v in vals]):.3f} | {med([v['mib_per_s'] for v in vals]):.1f} | {med(mem):.1f} |")
print("\nStreamed response, 256 MiB, unknown length:\n")
print("| Read size (native) | Reads in JS | ms | MiB/s |")
print("|---:|---:|---:|---:|")
for i, s in enumerate(ok[0]["result"]["stream"]):
    vals = [r["result"]["stream"][i] for r in ok]
    print(f"| {s['chunk']} | {med([v['reads'] for v in vals]):.0f} | {med([v['ms'] for v in vals]):.0f} | {med([v['mib_per_s'] for v in vals]):.0f} |")
smem = [r["memory"].get("stream", {}).get("peak_above_start_mb") for r in ok]
print(f"\nPeak tree RSS above start during the stream phase: {med([m for m in smem if m is not None]):.1f} MB")
bp = [r["result"]["backpressure"] for r in ok]
print(f"\nBackpressure (64 MiB stream, JS pauses 2 s after the first read): pulled at pause "
      f"{[b['pulled_at_pause'] for b in bp]}, after pause {[b['pulled_after_pause'] for b in bp]}")
bmem = [r["memory"].get("backpressure", {}).get("peak_above_start_mb") for r in ok]
print(f"Peak tree RSS above start during that phase: {med([m for m in bmem if m is not None]):.1f} MB")
print(f"\nStreaming upload (ReadableStream request body): {ok[0]['result']['upload_stream']}")
