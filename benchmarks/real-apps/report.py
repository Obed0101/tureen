"""Summarize one real-app run. Missing observations are never zeroes."""
import argparse
import importlib.util
import json
import math
from collections import defaultdict
from pathlib import Path

spec = importlib.util.spec_from_file_location(
    "hello_summary", Path(__file__).resolve().parent.parent / "hello/summary.py")
hello = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hello)

PROFILES = ("tureen", "default", "optimized")
SERIES = ("incremental-ms", "first-uncontrolled-fcp-ms", "warm-fcp-ms", "Pss-KiB", "Rss-KiB")
LIMITS = {"deb-bytes": {"default": 1.10, "optimized": 1.10}, "Pss-KiB": {"default": 1.10, "optimized": 1.10},
          "footprint-allocated-bytes": {"default": 0.20}}


def fields(r):
    """Flatten one record of measure.py into metric names and values."""
    m = r["metric"]
    if m in ("install-ms", "cold-debug-ms", "cold-release-ms", "first-build-ms", "cargo-lock-unchanged"):
        return {m: r["value"]}
    if m == "incremental-ms":
        return {m: r["value"]}
    if m in ("node-modules", "debug-target", "release-target", "project"):
        return {f"{m}-{k}-bytes": v for k, v in r["size"].items()}
    if m == "package":
        out = {"deb-bytes": r["deb"], "binary-bytes": r["binary"], "tpak-bytes": r["tpak"]}
        out.update({f"installed-{k}-bytes": v for k, v in r["installed"].items()})
        return out
    if m == "global-tools":
        return {f"tools-{name}-{k}-bytes": v for name, size in r.items() if name != "metric"
                for k, v in size.items()}
    raise ValueError(f"unknown metric {m}")


def load(directory, runs):
    samples = defaultdict(lambda: defaultdict(list))
    for profile in PROFILES:
        path = directory / f"{profile}.jsonl"
        if path.exists():
            seen = set()
            for line in path.read_text().splitlines():
                r = json.loads(line)
                key = (r["metric"], r.get("sample"))
                if key in seen:
                    raise ValueError(f"{path.name}: duplicate {key}")
                seen.add(key)
                for metric, value in fields(r).items():
                    samples[metric][profile].append(value)
        path = directory / f"{profile}-launch.jsonl"
        if path.exists():
            for line in path.read_text().splitlines():
                r = json.loads(line)
                if not 1 <= r["sample"] <= runs:
                    raise ValueError(f"{path.name}: unexpected sample {r['sample']}")
                if r.get("FCP") is not None:
                    samples[r["category"] + "-fcp-ms"][profile].append(r["FCP"])
                if r["category"] == "warm":
                    for k in ("Pss", "Rss"):
                        samples[k + "-KiB"][profile].append(r[k])
    # Project footprint: the project tree plus every native output it kept.
    for profile in PROFILES:
        for k in ("allocated", "apparent"):
            parts = [samples[f"{p}-{k}-bytes"][profile] for p in ("project", "debug-target", "release-target")]
            needed = parts if profile == "default" else parts[:1]
            if all(len(p) == 1 for p in needed):
                samples[f"footprint-{k}-bytes"][profile].append(sum(p[0] for p in needed))
    return samples


def report(directory, runs=30):
    samples = load(directory, runs)
    results = {}
    for metric, variants in sorted(samples.items()):
        expected = runs if metric in SERIES else 1
        row = {"expected": expected}
        for profile in PROFILES:
            values = variants[profile]
            if any(type(v) not in (int, float) or not math.isfinite(v) or v < 0 for v in values):
                raise ValueError(f"invalid {metric} for {profile}")
            row[profile] = dict(hello.summarize(values) if values else {"n": 0}, missing=expected - len(values))
        comparisons = {}
        for competitor in PROFILES[1:]:
            left, right = variants["tureen"], variants[competitor]
            if not left or not right:
                continue
            ratio = row["tureen"]["median"] / row[competitor]["median"] if row[competitor]["median"] else None
            limit = LIMITS.get(metric, {}).get(competitor)
            complete = len(left) == len(right) == expected
            status = ("insufficient data" if not complete else "zero denominator" if ratio is None
                      else "descriptive" if limit is None else "met" if ratio <= limit else "not met")
            comparisons[competitor] = {
                "medianRatio": ratio, "maxRatio": limit, "status": status,
                "differenceCi95": hello.interval(left, right) if complete and expected >= 30 else None}
        results[metric] = dict(row, comparisons=comparisons)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--runs", type=int, default=30)
    args = parser.parse_args()
    print(json.dumps(report(args.directory, args.runs), indent=2, allow_nan=False))
