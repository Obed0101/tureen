#!/usr/bin/env python3
"""Print the E4 summary tables (Markdown) from results/."""
import json
import os
import sys

R = sys.argv[1]
m = json.load(open(os.path.join(R, "measure.json")))
bt = json.load(open(os.path.join(R, "build-times.json")))
kb = lambda b: f"{b / 1024:.0f}"
print("# E4 Linux summary\n")
print("| Lang | Mechanism | Profile | Files | Raw KiB | xz KiB | Functional | Module init µs (median) | Spawn→exit ms (median) |")
print("|---|---|---|---:|---:|---:|---|---:|---:|")
for name in sorted(m, key=lambda k: (m[k]["lang"], m[k]["mechanism"], ["minimal", "standard", "full"].index(m[k]["profile"]))):
    r = m[name]
    i = r["init"]
    init = f"{i['module_init_us']['median']:.0f}" if "module_init_us" in i else "error"
    wall = f"{i['wall_ms']['median']:.1f}" if "wall_ms" in i else "error"
    func = "ok" if r["func"]["ok"] else "FAIL"
    print(f"| {r['lang']} | {r['mechanism']} | {r['profile']} | {len(r['size']['files'])} | {kb(r['size']['bytes'])} | "
          f"{kb(r['size']['xz'])} | {func} | {init} | {wall} |")
print("\nBuild and link times (s):\n")
for k, v in bt.items():
    print(f"- {k}: {v}")
kc = os.path.join(R, "kit-contents.json")
if os.path.exists(kc):
    print("\nLink kit contents:\n\n```json\n" + open(kc).read() + "\n```")
