#!/usr/bin/env python3
"""Print the E9 summary table (Markdown) from results/."""
import json
import os
import re
import sys

R = sys.argv[1]
m = json.load(open(os.path.join(R, "measure.json")))
bt = json.load(open(os.path.join(R, "build-times.json")))
deps = {}
if os.path.exists(os.path.join(R, "Cargo.lock")):
    deps["rust"] = f"{open(os.path.join(R, 'Cargo.lock')).read().count('[[package]]') - 1} crates"
if os.path.exists(os.path.join(R, "go-modules.txt")):
    deps["go"] = f"{len(open(os.path.join(R, 'go-modules.txt')).read().split(chr(10))) - 2} modules"
deps["zig"] = "std only"
deps["cpp-dyn"] = deps["cpp-static"] = "OpenSSL, libzstd, BLAKE3 C"
print("# E9 Linux summary\n")
print("| Binary | Raw KiB | xz KiB | Shared libraries | Checks | Startup ms | Fetch ms | Fetch peak RSS MiB | Third-party code |")
print("|---|---:|---:|---|---|---:|---:|---:|---|")
for n, r in m.items():
    checks = "ok" if all(c["ok"] for c in r["checks"].values()) else "FAIL " + ",".join(k for k, c in r["checks"].items() if not c["ok"])
    libs = ", ".join(re.sub(r"\.so.*", "", x) for x in r["needed"]) or "none (static)"
    print(f"| {n} | {r['size']['bytes'] / 1024:.0f} | {r['size']['xz'] / 1024:.0f} | {libs} | {checks} | "
          f"{r['startup_ms']['median']:.2f} | {r['fetch_ms']['median']:.1f} | {r['fetch_rss_kib']['median'] / 1024:.1f} | {deps.get(n, '')} |")
print("\nClean build times (s, dependency sources already downloaded):\n")
for k, v in bt.items():
    print(f"- {k}: {v}")
