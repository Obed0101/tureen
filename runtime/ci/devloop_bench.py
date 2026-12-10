#!/usr/bin/env python3
"""Live update latency of `tureen dev` (Phase 4 exit criterion: p95 under
500 ms for CSS edits). Run under a display (Xvfb in CI).

Usage: devloop_bench.py <tureen> <workdir> <results dir> --mode static|vite
                        [--edits 50] [--reloads 10] [--manifest 3]

For each edit the script writes the file, then polls the page with
`tureen eval` until the change is visible. "observed" is the time from the
write to the first poll that sees it (an upper bound: it includes one eval
round trip). "host" is the latency `tureen dev` reports in `tureen updates`
(file modification time to the page confirming the update).
"""
import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import time


def run(tureen, *args, cwd=None, timeout=60, check=True):
    p = subprocess.run([tureen, *args, "--json"], cwd=cwd, capture_output=True, text=True, timeout=timeout)
    first = p.stdout.splitlines()[0] if p.stdout else ""
    try:
        out = json.loads(first) if first else {}
    except json.JSONDecodeError:
        out = {}
    if check and (p.returncode != 0 or out.get("ok") is False):
        raise RuntimeError(f"tureen {' '.join(args)} failed ({p.returncode}): {p.stdout[-2000:]} {p.stderr[-2000:]}")
    return out


def pct(values, q):
    s = sorted(values)
    if not s:
        return None
    k = (len(s) - 1) * q
    lo, hi = int(k), min(int(k) + 1, len(s) - 1)
    return round(s[lo] + (s[hi] - s[lo]) * (k - lo), 1)


def summary(values):
    return {
        "n": len(values),
        "p50": pct(values, 0.5),
        "p95": pct(values, 0.95),
        "max": round(max(values), 1) if values else None,
        "mean": round(statistics.mean(values), 1) if values else None,
    }


def wait_for(tureen, project, js, want, timeout_s=10.0):
    """Polls `tureen eval js` until it returns `want`; returns the time seen."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        out = run(tureen, "eval", js, "--project", project, check=False, timeout=15)
        if out.get("ok") and out.get("result") == want:
            return time.time()
        time.sleep(0.005)
    raise RuntimeError(f"timed out waiting for {js} == {want!r}")


def last_update(tureen, project, since):
    out = run(tureen, "updates", "--since", str(since), "--project", project)
    return out.get("updates", []), out.get("cursor", since)


def wait_update(tureen, project, since, level, timeout_s=10.0):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        ups, cursor = last_update(tureen, project, since)
        for u in ups:
            if u.get("level") == level and u.get("ok"):
                return u, u["seq"] + 1
        time.sleep(0.02)
    raise RuntimeError(f"no level {level} update reported")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tureen")
    ap.add_argument("workdir")
    ap.add_argument("results")
    ap.add_argument("--mode", choices=["static", "vite"], required=True)
    ap.add_argument("--edits", type=int, default=50)
    ap.add_argument("--reloads", type=int, default=10)
    ap.add_argument("--manifest", type=int, default=3)
    a = ap.parse_args()
    tureen = os.path.abspath(a.tureen)
    os.makedirs(a.results, exist_ok=True)
    project = os.path.join(os.path.abspath(a.workdir), f"bench-{a.mode}")
    shutil.rmtree(project, ignore_errors=True)
    template = "vanilla" if a.mode == "static" else "vite"
    run(tureen, "create", project, "--template", template)
    if a.mode == "vite":
        subprocess.run(["npm", "install", "--no-audit", "--no-fund", "--loglevel=error"], cwd=project, check=True,
                       timeout=600)
    src = "web" if a.mode == "static" else "src"
    css = os.path.join(project, src, "style.css")
    js = os.path.join(project, src, "main.js")
    manifest = os.path.join(project, "tureen.json")

    started = run(tureen, "dev", "--detach", "--project", project, timeout=120)
    session = started.get("session")
    result = {"mode": a.mode, "session_mode": started.get("mode")}
    try:
        wait_for(tureen, project, "document.readyState", "complete", 60)
        wait_for(tureen, project, "!!document.getElementById('increment')", True, 30)
        cursor = run(tureen, "updates", "--project", project).get("cursor", 1)
        base_css = open(css).read()

        # Level 1: CSS edits.
        observed, host = [], []
        for i in range(a.edits):
            color = f"rgb({(i * 37) % 256}, {(i * 91) % 256}, {(i * 53) % 256})"
            with open(css, "w") as f:
                f.write(base_css + f"\nbody {{ background-color: {color}; }}\n")
            t0 = time.time()
            seen = wait_for(tureen, project, "getComputedStyle(document.body).backgroundColor", color)
            observed.append((seen - t0) * 1000)
            u, cursor = wait_update(tureen, project, cursor, 1)
            host.append(u.get("ms", 0))
            time.sleep(0.15)
        result["css"] = {"observed_ms": summary(observed), "host_ms": summary(host)}

        # Level 2: script edits reload the page.
        base_js = open(js).read()
        observed, host = [], []
        for i in range(a.reloads):
            with open(js, "w") as f:
                f.write(base_js + f"\nwindow.__benchMark = {i + 1};\n")
            t0 = time.time()
            seen = wait_for(tureen, project, "window.__benchMark", i + 1, 20)
            observed.append((seen - t0) * 1000)
            u, cursor = wait_update(tureen, project, cursor, 2, 20)
            host.append(u.get("ms", 0))
            time.sleep(0.2)
        result["reload"] = {"observed_ms": summary(observed), "host_ms": summary(host)}

        # Level 3: manifest edits recreate the windows.
        base_m = json.load(open(manifest))
        observed, host = [], []
        for i in range(a.manifest):
            m = json.loads(json.dumps(base_m))
            m["windows"][0]["title"] = f"Bench {i + 1}"
            with open(manifest, "w") as f:
                json.dump(m, f, indent=2)
            t0 = time.time()
            u, cursor = wait_update(tureen, project, cursor, 3, 30)
            wait_for(tureen, project, "document.readyState", "complete", 30)
            observed.append((time.time() - t0) * 1000)
            host.append(u.get("ms", 0))
            time.sleep(0.3)
        result["manifest"] = {"observed_ms": summary(observed), "host_ms": summary(host)}
        logs = run(tureen, "logs", "--level", "error", "--project", project)
        result["errors_logged"] = len(logs.get("entries", []))
    finally:
        run(tureen, "session", "stop", session or "", check=False)

    p95 = result["css"]["observed_ms"]["p95"]
    result["criterion"] = {"css_p95_under_ms": 500, "pass": p95 is not None and p95 < 500}
    with open(os.path.join(a.results, f"devloop-{a.mode}.json"), "w") as f:
        json.dump(result, f, indent=2)
    print(json.dumps(result, indent=2))
    return 0 if result["criterion"]["pass"] and result["errors_logged"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
