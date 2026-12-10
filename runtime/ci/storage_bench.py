#!/usr/bin/env python3
"""Phase 5 storage benchmark (specs/BENCHMARK_METHODOLOGY.md#storage).

Measures what Tureen adds to disk per project and globally:

  1. 50 projects on the same runtime version: `tureen create`, then
     `tureen runtime fetch` (records tureen.lock), then `tureen build`.
     Reports the bytes each step adds inside the project, apparent and
     allocated, split into metadata (tureen.lock), build staging
     (.tureen/) and the release archive (release/), and the store size.
  2. N-project scaling: 1, 5, 10 and 20 projects, each locked to a
     different runtime version (synthetic versions of the same binary).
  3. After GC: store size after `tureen cache gc` once the projects are
     deleted, and after `tureen clean` in the remaining projects.

Run after dist_check.py, which leaves a signed origin directory.
Usage: storage_bench.py --tureen <cli> --release <tureen-release> --runtime <tureen-runtime>
                        --key <dir> --work <dir> --res <dir>
"""
import argparse
import json
import os
import shutil
import subprocess
import sys

A = None


def run(cmd, env=None):
    e = dict(os.environ)
    e["TUREEN_HOME"] = A.home
    if env:
        e.update(env)
    p = subprocess.run(cmd, env=e, capture_output=True, text=True, timeout=600)
    if p.returncode != 0:
        raise SystemExit(f"{' '.join(cmd[:3])} failed ({p.returncode}): {p.stdout[-400:]} {p.stderr[-400:]}")
    return p.stdout


def tureen(*args):
    out = run([A.tureen, *args, "--json"])
    return json.loads(out.strip().splitlines()[-1]) if out.strip() else {}


def du(path):
    """Apparent and allocated bytes of regular files under path (hard links once)."""
    apparent = allocated = 0
    seen = set()
    if not os.path.exists(path):
        return {"apparent": 0, "allocated": 0}
    walk = [(path, [], [""])] if os.path.isfile(path) else os.walk(path)
    for root, _, files in walk:
        for f in files:
            p = os.path.join(root, f) if f else root
            st = os.lstat(p)
            if (st.st_dev, st.st_ino) in seen:
                continue
            seen.add((st.st_dev, st.st_ino))
            apparent += st.st_size
            allocated += st.st_blocks * 512
    return {"apparent": apparent, "allocated": allocated}


def add(a, b):
    return {k: a[k] + b[k] for k in a}


def publish(origin, version, runtime):
    d = os.path.join(A.work, "bins", version)
    os.makedirs(d, exist_ok=True)
    exe = os.path.join(d, "tureen-runtime")
    with open(runtime, "rb") as f:
        data = f.read()
    with open(exe, "wb") as f:
        # Distinct content per synthetic version, same size class as a real release.
        f.write(data + version.encode().ljust(64, b"\0"))
    os.chmod(exe, 0o755)
    out = run([A.release, "runtime", "--version", version, "--target", "linux-x64", "--profile", "minimal",
               "--flavor", "release", "--out", origin, exe]).strip()
    run(["minisign", "-S", "-s", os.path.join(A.key, "sec"), "-m", out, "-t", "tureen storage benchmark"])


def make_project(path, version=None):
    tureen("create", path, "--name", os.path.basename(path))
    args = ["runtime", "fetch", "--project", path, "--flavor", "release", "--origin", A.origin]
    if version:
        args += ["--version", version]
    tureen(*args)
    return tureen("build", "--project", path, "--offline")


def main():
    global A
    ap = argparse.ArgumentParser()
    for a in ("--tureen", "--release", "--runtime", "--key", "--work", "--res"):
        ap.add_argument(a, required=True)
    A = ap.parse_args()
    shutil.rmtree(A.work, ignore_errors=True)
    os.makedirs(A.work)
    A.home = os.path.join(A.work, "home")
    A.origin = os.path.join(A.work, "origin")
    fs_type = subprocess.run(["stat", "-f", "-c", "%T", A.work], capture_output=True, text=True).stdout.strip()
    version = json.loads(run([A.tureen, "version", "--json"]))["version"]
    publish(A.origin, version, A.runtime)
    report = {"filesystem": fs_type, "runtimeVersion": version, "runtimeBytes": os.path.getsize(A.runtime)}

    # 1. 50 projects, one runtime version.
    projects = os.path.join(A.work, "projects")
    os.makedirs(projects)
    totals = {"metadata": {"apparent": 0, "allocated": 0}, "staging": {"apparent": 0, "allocated": 0},
              "release": {"apparent": 0, "allocated": 0}}
    store_sizes = []
    build_ms = []
    for i in range(50):
        p = os.path.join(projects, f"app{i:02d}")
        b = make_project(p)
        totals["metadata"] = add(totals["metadata"], du(os.path.join(p, "tureen.lock")))
        totals["staging"] = add(totals["staging"], du(os.path.join(p, ".tureen")))
        totals["release"] = add(totals["release"], du(os.path.join(p, "release")))
        build_ms.append(b["timing"]["totalMs"])
        store_sizes.append(du(A.home)["apparent"])
    n = 50
    per = {k: {kk: v // n for kk, v in t.items()} for k, t in totals.items()}
    report["sameVersion"] = {
        "projects": n,
        "perProject": per,
        "perProjectNative": {k: per["staging"][k] for k in ("apparent", "allocated")},
        "storeAfterFirst": store_sizes[0],
        "storeAfterLast": store_sizes[-1],
        "storeGrowthAfterFirst": store_sizes[-1] - store_sizes[0],
        "buildMs": {"min": min(build_ms), "median": sorted(build_ms)[n // 2], "max": max(build_ms)},
    }

    # 2. N-project scaling on different runtime versions.
    scaling = []
    versions = [f"0.4.{100 + i}" for i in range(20)]
    for v in versions:
        publish(A.origin, v, A.runtime)
    for count in (1, 5, 10, 20):
        home = os.path.join(A.work, f"home-scale-{count}")
        A.home, saved = home, A.home
        base = os.path.join(A.work, f"scale-{count}")
        os.makedirs(base)
        proj = {"apparent": 0, "allocated": 0}
        for i in range(count):
            p = os.path.join(base, f"app{i:02d}")
            make_project(p, versions[i])
            proj = add(proj, add(du(os.path.join(p, ".tureen")), du(os.path.join(p, "tureen.lock"))))
        scaling.append({"projects": count, "versions": count, "store": du(home), "projectsTureen": proj})
        A.home = saved
    report["scaling"] = scaling

    # 3. After cleanup: delete half the projects, gc; `tureen clean` in the rest.
    for i in range(25):
        shutil.rmtree(os.path.join(projects, f"app{i:02d}"))
    before = du(A.home)
    g = tureen("cache", "gc")
    after_gc = du(A.home)
    for i in range(25, 50):
        tureen("clean", "--project", os.path.join(projects, f"app{i:02d}"))
    left = {"apparent": 0, "allocated": 0}
    for i in range(25, 50):
        p = os.path.join(projects, f"app{i:02d}")
        left = add(left, add(du(os.path.join(p, ".tureen")), du(os.path.join(p, "tureen.lock"))))
    report["afterCleanup"] = {"storeBefore": before, "storeAfterGc": after_gc, "gcRemoved": len(g.get("removed", [])),
                              "tureenFilesIn25ProjectsAfterClean": left}
    ok = report["sameVersion"]["perProjectNative"]["allocated"] < 1_000_000 and \
        report["sameVersion"]["storeGrowthAfterFirst"] < 64 * 1024
    report["acceptance"] = {"under1MBNativePerProject": ok}
    with open(os.path.join(A.res, "storage.json"), "w") as f:
        json.dump(report, f, indent=2)
        f.write("\n")
    s = report["sameVersion"]
    print(f"filesystem {fs_type}; runtime {report['runtimeBytes']} bytes")
    print(f"50 projects, one version: per project metadata {s['perProject']['metadata']['apparent']} B, "
          f"staging {s['perProject']['staging']['apparent']} B apparent / {s['perProject']['staging']['allocated']} B "
          f"allocated, release archive {s['perProject']['release']['apparent']} B; store {s['storeAfterFirst']} -> "
          f"{s['storeAfterLast']} B; build {s['buildMs']}")
    for r in scaling:
        print(f"{r['projects']} projects on {r['versions']} versions: store {r['store']['apparent']} B, "
              f"project .tureen+lock {r['projectsTureen']['apparent']} B")
    c = report["afterCleanup"]
    print(f"gc after deleting 25 projects: {c['storeBefore']['apparent']} -> {c['storeAfterGc']['apparent']} B; "
          f"after clean: {c['tureenFilesIn25ProjectsAfterClean']['apparent']} B in 25 projects")
    print(f"storage: {'ok' if ok else 'FAILED'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
