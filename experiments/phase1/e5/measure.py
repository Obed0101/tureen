#!/usr/bin/env python3
"""Run the E5 host once (under a display) and sample the process tree's RSS.

The host prints `PHASE <name> <CLOCK_MONOTONIC ns>` when the page starts a
phase; for each phase the script reports the peak tree RSS above the value
at the start of the phase. Usage: measure.py HOST PAGE OUT_JSON
"""
import json
import os
import subprocess
import sys
import threading
import time

host, page, out = sys.argv[1:4]


def tree_rss_kb(root):
    kids = {}
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            ppid = int(open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()[1])
        except OSError:
            continue
        kids.setdefault(ppid, []).append(int(pid))
    total, stack = 0, [root]
    while stack:
        p = stack.pop()
        stack += kids.get(p, [])
        try:
            for line in open(f"/proc/{p}/status"):
                if line.startswith("VmRSS:"):
                    total += int(line.split()[1])
        except OSError:
            pass
    return total


p = subprocess.Popen([host], env=dict(os.environ, TUREEN_PAGE=page), stdout=subprocess.PIPE, text=True)
samples = []
stop = False


def sampler():
    while not stop:
        samples.append((time.monotonic_ns(), tree_rss_kb(p.pid)))
        time.sleep(0.02)


th = threading.Thread(target=sampler)
th.start()
phases, result = [], None
try:
    for line in p.stdout:
        if line.startswith("PHASE "):
            _, name, t = line.split()
            phases.append((name, int(t)))
        elif line.startswith("RESULT "):
            result = json.loads(line[7:])
    p.wait(timeout=1800)
finally:
    stop = True
    th.join()
    if p.poll() is None:
        p.kill()

mem = {}
for i, (name, t) in enumerate(phases):
    t_end = phases[i + 1][1] if i + 1 < len(phases) else float("inf")
    inside = [kb for ts, kb in samples if t <= ts < t_end]
    before = [kb for ts, kb in samples if ts < t]
    if inside and before:
        mem[name] = {"start_mb": before[-1] / 1024, "peak_mb": max(inside) / 1024,
                     "peak_above_start_mb": (max(inside) - before[-1]) / 1024}
json.dump({"result": result, "memory": mem, "exit": p.returncode}, open(out, "w"), indent=2)
print(json.dumps({"timer": (result or {}).get("timer"), "error": (result or {}).get("error"), "exit": p.returncode}))
