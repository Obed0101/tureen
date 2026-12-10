#!/usr/bin/env python3
"""Run the E3 host once and store its report.
Usage: measure.py HOST PAGE OUT_JSON [CYCLES]
The host prints RESULT lines (from the page) and one FINAL line (its own
counters after every window has closed and every worker has finished)."""
import json
import os
import subprocess
import sys
import time

host, page, out = sys.argv[1:4]
cycles = sys.argv[4] if len(sys.argv) > 4 else "20"
env = dict(os.environ, TUREEN_PAGE=page, TUREEN_CYCLES=cycles)
t0 = time.monotonic()
try:
    p = subprocess.run([host], env=env, capture_output=True, text=True, timeout=600)
    stdout, code = p.stdout, p.returncode
    stderr = p.stderr
except subprocess.TimeoutExpired as e:
    stdout = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
    stderr, code = "timeout", "timeout"
res = {"exit": code, "wall_s": round(time.monotonic() - t0, 2), "results": [], "final": None}
for line in stdout.splitlines():
    if line.startswith("RESULT "):
        try:
            res["results"].append(json.loads(line[7:]))
        except ValueError:
            res["results"].append({"unparsed": line[7:500]})
    elif line.startswith("FINAL "):
        res["final"] = json.loads(line[6:])
# Keep only lines from the host itself or a crash, not GTK warnings in bulk.
res["stderr_tail"] = [l for l in stderr.splitlines() if l.strip()][-15:]
json.dump(res, open(out, "w"), indent=2)
main = next((r for r in res["results"] if r.get("phase") == "main"), {})
print(json.dumps({"exit": code, "wall_s": res["wall_s"], "error": main.get("error"),
                  "final": res["final"] and res["final"]["stats"]}))
