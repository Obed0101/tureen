#!/usr/bin/env python3
"""Where does the PSS of an E1 binary go? (follow-up to the E1 memory result)

For each binary: N runs in `ram` mode; 10 s after READY, record PSS per
process of the tree (by command name) and, for the UI process, PSS per
mapping (file path, or [heap], [stack], [anon]). Prints medians.
Usage: pss_breakdown.py RUNS OUT_JSON BINARY...
"""
import json
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import measure  # noqa: E402  (reuses process-tree helpers)

runs, out, binaries = int(sys.argv[1]), sys.argv[2], sys.argv[3:]


def per_process(root):
    res = {}
    for pid in measure.tree(root):
        try:
            comm = open(f"/proc/{pid}/comm").read().strip()
            pss = next(int(l.split()[1]) for l in open(f"/proc/{pid}/smaps_rollup") if l.startswith("Pss:"))
        except (OSError, StopIteration):
            continue
        key = "ui" if pid == root else comm
        res[key] = res.get(key, 0) + pss
    return res


def per_mapping(pid):
    res, name = {}, None
    for line in open(f"/proc/{pid}/smaps"):
        parts = line.split()
        if "-" in parts[0] and len(parts) >= 5 and ":" in parts[3]:
            name = parts[5] if len(parts) >= 6 else "[anon]"
            name = os.path.basename(name) if name.startswith("/") else name
        elif parts[0] == "Pss:":
            res[name] = res.get(name, 0) + int(parts[1])
    return res


def anon_detail(pid):
    """Largest anonymous mappings of the UI process, with THP use."""
    maps, cur = [], None
    for line in open(f"/proc/{pid}/smaps"):
        parts = line.split()
        if "-" in parts[0] and len(parts) >= 5 and ":" in parts[3]:
            lo, hi = (int(x, 16) for x in parts[0].split("-"))
            cur = {"name": parts[5] if len(parts) >= 6 else "[anon]", "size_kb": (hi - lo) // 1024, "perms": parts[1]}
            maps.append(cur)
        elif parts[0] in ("Pss:", "AnonHugePages:"):
            cur[parts[0][:-1].lower() + "_kb"] = int(parts[1])
    anon = [m for m in maps if m["name"] == "[anon]"]
    anon.sort(key=lambda m: -m.get("pss_kb", 0))
    limits = [l.strip() for l in open(f"/proc/{pid}/limits") if l.startswith("Max stack size")]
    threads = len(os.listdir(f"/proc/{pid}/task"))
    groups = {}
    for m in anon:
        g = groups.setdefault(m["size_kb"], {"size_kb": m["size_kb"], "count": 0, "pss_kb": 0})
        g["count"] += 1
        g["pss_kb"] += m.get("pss_kb", 0)
    by_size = sorted(groups.values(), key=lambda g: -g["pss_kb"])
    return {"anon_by_size": by_size[:12], "anon_count": len(anon), "top_anon": anon[:8], "stack_limit": limits, "threads": threads,
            "thp": open("/sys/kernel/mm/transparent_hugepage/enabled").read().strip()}


def one(binary):
    import subprocess
    p = subprocess.Popen([binary], env=dict(os.environ, TUREEN_BENCH="ram"), stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, start_new_session=True)
    try:
        for line in measure.lines_until(p, time.monotonic() + 40):
            if line.startswith("READY "):
                time.sleep(10)
                detail[os.path.basename(binary)] = anon_detail(p.pid)
                return per_process(p.pid), per_mapping(p.pid)
    finally:
        measure.kill_tree(p)
    return None, None


def medians(dicts):
    keys = sorted({k for d in dicts for k in d})
    return {k: statistics.median(d.get(k, 0) for d in dicts) / 1024 for k in keys}


result, detail = {}, {}
for b in binaries:
    procs, maps = [], []
    for _ in range(runs):
        pp, mm = one(b)
        if pp:
            procs.append(pp)
            maps.append(mm)
    m = medians(maps)
    result[os.path.basename(b)] = {
        "runs": len(procs),
        "process_pss_mb": medians(procs),
        "ui_top_mappings_mb": dict(sorted(m.items(), key=lambda kv: -kv[1])[:15]),
        "ui_all_mappings_mb": m,
    }
json.dump(result, open(out, "w"), indent=2)
json.dump(detail, open(out.replace(".json", "-anon.json"), "w"), indent=2)
for b, d in detail.items():
    print(b, "threads", d["threads"], d["stack_limit"], d["thp"])
    print("   anon mappings:", d["anon_count"])
    for g in d["anon_by_size"][:8]:
        print("   ", g)
for b, r in result.items():
    print(b, json.dumps(r["process_pss_mb"]))
    print("  top UI mappings:", json.dumps({k: round(v, 2) for k, v in list(r["ui_top_mappings_mb"].items())[:8]}))
