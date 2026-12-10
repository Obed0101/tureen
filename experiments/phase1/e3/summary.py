#!/usr/bin/env python3
"""Summarize E3 runs as Markdown (medians across runs where numeric)."""
import glob
import json
import os
import statistics
import sys

R = sys.argv[1]
runs = [json.load(open(f)) for f in sorted(glob.glob(os.path.join(R, "run-*.json")))]
med = lambda xs: statistics.median(xs) if xs else float("nan")


def phase(r, name):
    return next((x for x in r["results"] if x.get("phase") == name), {})


print(f"# E3 Linux summary\n\n{len(runs)} runs.\n")
for i, r in enumerate(runs, 1):
    m = phase(r, "main")
    print(f"- run {i}: exit {r['exit']}, {r['wall_s']} s, page error: {m.get('error')}, "
          f"calls settled twice: {m.get('settled_twice')}")
ok = [r for r in runs if phase(r, "main") and not phase(r, "main").get("error") and r["final"]]
if not ok:
    sys.exit(0)
M = [phase(r, "main") for r in ok]

print("\nRound trip, sequential echo calls, native clock (µs):\n")
print("| n | mean | p50 | p95 | p99 | max |\n|---:|---:|---:|---:|---:|---:|")
k = ["mean_us", "p50_us", "p95_us", "p99_us", "max_us"]
print(f"| {M[0]['rtt']['n']} | " + " | ".join(f"{med([m['rtt'][x] for m in M]):.1f}" for x in k) + " |")

print("\nBursts of 10,000 concurrent calls:\n")
print("| Burst | Limit | Wall ms | OK | E_LIMIT | Other | Host max in flight |\n|---|---:|---:|---:|---:|---:|---:|")
for key in ["burst_default_limit", "burst_10k", "burst_echo_10k"]:
    b = [m[key] for m in M]
    other = [sum(v for kk, v in x.items() if kk.startswith("E_") and kk != "E_LIMIT") for x in b]
    print(f"| {key} ({b[0]['op']} {b[0]['ms']} ms) | {b[0]['limit']} | {med([x['wall_ms'] for x in b]):.0f} | "
          f"{med([x['ok'] for x in b]):.0f} | {med([x.get('E_LIMIT', 0) for x in b]):.0f} | {med(other):.0f} | "
          f"{med([x['native']['max_inflight'] for x in b]):.0f} |")

c = [m["cancel"] for m in M]
print("\nCancellation (1,000 timer calls of 2 s and 64 blocking calls of 200 ms; every second one aborted after 100 ms):\n")
for x in c:
    d = {kk: x["after"][kk] - x["before"][kk] for kk in ["cancelled_by_js", "observed_cancel", "dropped_late"]}
    print(f"- aborted {x['aborted']}, abort→reject {x['abort_to_reject_ms']:.1f} ms; sleep {x['per']['sleep']}; "
          f"spin {x['per']['spin']}; host: {d}, calls alive after: {x['after']['calls_alive']}")

print("\nCredit-limited stream, 256 MiB:\n")
print("| Chunk | Window | ms | MiB/s |\n|---:|---:|---:|---:|")
for i, s in enumerate(M[0]["streams"]):
    v = [m["streams"][i] for m in M]
    print(f"| {s['chunk']} | {s['window']} | {med([x['ms'] for x in v]):.0f} | {med([x['mib_per_s'] for x in v]):.0f} |")
print("\nPause 2 s after the first chunk (window 4):",
      [(m["stream_pause"]["at_pause"], m["stream_pause"]["after_pause"]) for m in M])
print("\nStream cancel after 100 chunks:", [{kk: m["stream_cancel"].get(kk) for kk in ["read_before_cancel", "cancelled_outstanding"]} for m in M])
print("\nRequest beyond the credit window:", [m["credit"] for m in M])
print("\nDuplicate id and unknown op:", M[0]["dup"])

print("\nNavigation with calls in flight (host counters 1.5 s after the new page loaded):\n")
for r in ok:
    s = phase(r, "after_nav").get("stats", {})
    print(f"- cancelled_on_nav {s.get('cancelled_on_nav')}, calls_alive {s.get('calls_alive')}, "
          f"streams_alive {s.get('streams_alive')}, jobs_alive {s.get('jobs_alive')}")

print("\nWindow cycles (each closes with ~1,000 calls and a stream in flight):\n")
print("| Run | Cycles | RSS first KiB | RSS last KiB | Child processes first/last | Final calls/windows/streams/jobs alive | Cancelled on close | Late completions dropped |")
print("|---:|---:|---:|---:|---|---|---:|---:|")
for i, r in enumerate(ok, 1):
    cy, f = r["final"]["cycles"], r["final"]["stats"]
    print(f"| {i} | {len(cy)} | {cy[0]['rss_kb']} | {cy[-1]['rss_kb']} | {cy[0]['children']}/{cy[-1]['children']} | "
          f"{f['calls_alive']}/{f['windows_alive']}/{f['streams_alive']}/{f['jobs_alive']} | {f['cancelled_on_close']} | {f['dropped_late']} |")
print("\nRSS by cycle (run 1, KiB):", [x["rss_kb"] for x in ok[0]["final"]["cycles"]])

a = os.path.join(R, "asan-report.json")
if os.path.exists(a):
    rep = json.load(open(a))
    ar = json.load(open(os.path.join(R, "asan-run.json")))
    print(f"\nAddressSanitizer run: exit {ar['exit']}, final {ar['final'] and ar['final']['stats']}")
    print(f"ASan errors: {rep['asan_errors']}; leak reports {rep['leak_reports_total']}\n")
    print("| Leak kind and innermost host function | Reports | Bytes | First library frames |\n|---|---:|---:|---|")
    for k, v in rep["by_innermost_host_function"].items():
        print(f"| {k} | {v['reports']} | {v['bytes']} | {', '.join(f'{x} ({n})' for x, n in v['first_library'].items())} |")
