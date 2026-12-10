#!/usr/bin/env python3
"""E4 checks and measurements for every variant in OUT (run under a display).

func: run the page test once; check the module list, pings and real ops.
init: process spawn -> modules initialized -> exit (TUREEN_BENCH=init), RUNS
      runs after 3 warm-ups. The process reports gtk_init time and module
      init time (static section walk plus dlopen) with CLOCK_MONOTONIC.
size: every shipped file (app + modules/*.so), raw and xz -9e per file.
Usage: measure.py OUT_DIR RESULT_JSON RUNS
"""
import glob
import json
import lzma
import os
import statistics
import subprocess
import sys
import time

out_dir, result_json, runs = sys.argv[1], sys.argv[2], int(sys.argv[3])
STANDARD = ["fs", "clipboard", "dialog", "shell", "notification", "menu"]
PROFILES = {"minimal": [], "standard": STANDARD, "full": STANDARD + ["store", "process", "sql"]}
EXPECT_OPS = {
    "fs": {"fs.write": "", "fs.read": "hello é", "fs.stat": "8", "fs.remove": ""},
    "clipboard": {"clipboard.write": "", "clipboard.read": "clip é"},
    "menu": {"menu.set": "2"},
    "store": {"store.set": "", "store.get": "v"},
    "process": {"process.run": "hi\n"},
    "sql": {"sql.exec": "2"},
}


def env_for(d):
    env = dict(os.environ)
    lst = os.path.join(d, "modules.list")
    if os.path.exists(lst):
        env["TUREEN_MODULES"] = open(lst).read().strip()
    return env


def func(d, mods):
    env = env_for(d)
    env["TUREEN_BENCH"] = "func"
    try:
        p = subprocess.run([os.path.join(d, "app")], env=env, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired:
        return {"ok": False, "why": "timeout"}
    res = None
    for line in p.stdout.splitlines():
        if line.startswith("RESULT "):
            res = json.loads(line[7:])
    if res is None:
        return {"ok": False, "why": f"no result (exit {p.returncode})", "stderr": p.stderr[-800:]}
    problems = []
    if res.get("modules") != ["core"] + mods and sorted(res.get("modules", [])) != sorted(["core"] + mods):
        problems.append(f"modules {res.get('modules')}")
    for m in ["core"] + mods:
        if res.get("ping", {}).get(m) != m:
            problems.append(f"ping {m}")
    for m in mods:
        for k, v in EXPECT_OPS.get(m, {}).items():
            if res.get("ops", {}).get(k) != v:
                problems.append(f"{k}={res.get('ops', {}).get(k)!r}")
    if res.get("unknown") != "rejected":
        problems.append("unknown op accepted")
    return {"ok": not problems, "problems": problems, "result": res}


def init_runs(d, n):
    env = env_for(d)
    env["TUREEN_BENCH"] = "init"
    wall, gtk, mods = [], [], []
    for i in range(n + 3):
        t0 = time.monotonic_ns()
        p = subprocess.run([os.path.join(d, "app")], env=env, capture_output=True, text=True, timeout=30)
        t1 = time.monotonic_ns()
        line = next((l for l in p.stdout.splitlines() if l.startswith("INIT ")), None)
        if p.returncode != 0 or line is None:
            return {"error": f"exit {p.returncode}: {p.stderr[-300:]}"}
        if i < 3:
            continue
        _, g, m, cnt = line.split()
        wall.append((t1 - t0) / 1e6)
        gtk.append(int(g) / 1e3)
        mods.append(int(m) / 1e3)
    q = lambda xs: {"median": statistics.median(xs), "p95": sorted(xs)[int(len(xs) * 0.95) - 1], "min": min(xs)}
    return {"n": n, "modules_initialized": int(cnt), "wall_ms": q(wall), "gtk_init_us": q(gtk), "module_init_us": q(mods)}


def sizes(d):
    files = [os.path.join(d, "app")] + sorted(glob.glob(os.path.join(d, "modules", "*.so")))
    per = {}
    for f in files:
        data = open(f, "rb").read()
        per[os.path.relpath(f, d)] = {"bytes": len(data), "xz": len(lzma.compress(data, preset=9 | lzma.PRESET_EXTREME))}
    return {"files": per, "bytes": sum(v["bytes"] for v in per.values()), "xz": sum(v["xz"] for v in per.values())}


results = {}
for d in sorted(glob.glob(os.path.join(out_dir, "*-*-*"))):
    name = os.path.basename(d)
    lang, mech, prof = name.split("-")
    mods = PROFILES[prof]
    # Strip uniformly (rustc and zig already strip; this is a no-op check).
    for f in [os.path.join(d, "app")] + glob.glob(os.path.join(d, "modules", "*.so")):
        subprocess.run(["strip", "--strip-unneeded" if f.endswith(".so") else "--strip-all", f], check=False)
    r = {"lang": lang, "mechanism": mech, "profile": prof, "size": sizes(d), "func": func(d, mods)}
    r["init"] = init_runs(d, runs)
    results[name] = r
    print(f"{name}: func={'ok' if r['func']['ok'] else r['func']} xz={r['size']['xz']} "
          f"init_us={r['init'].get('module_init_us', r['init']).get('median') if 'module_init_us' in r['init'] else r['init']}",
          flush=True)
json.dump(results, open(result_json, "w"), indent=2)
