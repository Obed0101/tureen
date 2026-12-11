"""Measure how much of each pinned Tauri v2 app `tureen migrate` maps.

Usage: migrate_coverage.py <tureen> <corpus.json> <workdir> [app ...]

Each app is fetched at its pinned commit (shallow) into <workdir>/<app>.
The script runs `tureen migrate --from tauri <app> --report --json` and
prints one JSON object per app and a Markdown table. Items are the rows of
the report sections; "n.a." rows are excluded from the denominator. An app
that the command cannot analyze is reported with its error.
"""
import json
import subprocess
import sys
from pathlib import Path

STATUSES = ("mapped", "partial", "manual", "not-implemented")


def fetch(workdir, name, spec):
    dest = workdir / name
    if (dest / ".git").is_dir():
        head = subprocess.run(["git", "-C", str(dest), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
        if head == spec["commit"]:
            return dest
    subprocess.run(["rm", "-rf", "--", str(dest)], check=True)
    subprocess.run(["git", "init", "-q", str(dest)], check=True)
    subprocess.run(["git", "-C", str(dest), "fetch", "-q", "--depth", "1", spec["repo"], spec["commit"]], check=True)
    subprocess.run(["git", "-C", str(dest), "checkout", "-q", "FETCH_HEAD"], check=True)
    return dest


def measure(tureen, checkout):
    run = subprocess.run([tureen, "migrate", "--from", "tauri", str(checkout), "--report", "--json"],
                         capture_output=True, text=True)
    doc = json.loads(run.stdout)
    if "summary" not in doc:
        return {"error": doc.get("error", {}).get("message", run.stdout[:200])}
    return rates(doc["summary"])


def rates(summary):
    total = sum(summary.get(s, 0) for s in STATUSES)
    mapped, partial = summary.get("mapped", 0), summary.get("partial", 0)
    return {
        "items": total,
        **{s: summary.get(s, 0) for s in STATUSES},
        "mapped_pct": round(100 * mapped / total, 1) if total else 0.0,
        "covered_pct": round(100 * (mapped + partial) / total, 1) if total else 0.0,
    }


def main(tureen, corpus, workdir, *only):
    apps = json.loads(Path(corpus).read_text())
    work = Path(workdir)
    work.mkdir(parents=True, exist_ok=True)
    rows = {}
    for name, spec in apps.items():
        if only and name not in only:
            continue
        rows[name] = {"commit": spec["commit"], **measure(tureen, fetch(work, name, spec))}
    print(json.dumps(rows, indent=2))
    print("\n| App | Items | Mapped | Partial | Manual | Not implemented | Mapped % | Mapped or partial % |")
    print("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for name, r in rows.items():
        if "error" in r:
            print(f"| {name} | error: {r['error']} | | | | | | |")
            continue
        print(f"| {name} | {r['items']} | {r['mapped']} | {r['partial']} | {r['manual']} | {r['not-implemented']} "
              f"| {r['mapped_pct']} | {r['covered_pct']} |")


if __name__ == "__main__":
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
