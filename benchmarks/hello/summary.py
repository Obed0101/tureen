"""Summarize one Linux hello run. Missing observations are never zeroes."""
import argparse
import json
import math
import random
import statistics
from collections import defaultdict
from pathlib import Path


PROFILES = ("tureen", "default", "optimized")
BUILDS = ("clean-empty-store-ms", "clean-warm-global-ms", "incremental-ms")
CATEGORIES = ("first-uncontrolled", "warm")
SERIES = (*BUILDS, *(c + "-fcp-ms" for c in CATEGORIES), "Pss-KiB", "Rss-KiB")
SINGLE = ("first-build-ms", "package-bytes", "installed-apparent-bytes",
          "installed-allocated-bytes", "binary-bytes", "deb-bytes",
          "storage-10-apparent-bytes", "storage-10-allocated-bytes")
LIMITS = {"package-bytes": 1.10, "deb-bytes": 1.10, "Pss-KiB": 1.10,
          "storage-10-apparent-bytes": 0.20, "storage-10-allocated-bytes": 0.20}


def summarize(values):
    ordered = sorted(values)
    return dict(n=len(values), median=statistics.median(values),
                p95=ordered[math.ceil(len(values)*0.95)-1], min=ordered[0], max=ordered[-1])


def interval(left, right):
    rng = random.Random(10)
    diffs = sorted(statistics.median(rng.choices(left, k=len(left))) -
                   statistics.median(rng.choices(right, k=len(right))) for _ in range(10000))
    return [diffs[249], diffs[9749]]


def observations(r, launch, profile):
    """Return (record identity, fields); store snapshots are not repetitions."""
    if launch:
        category = r["category"]
        if category not in CATEGORIES:
            raise ValueError(f"unknown launch category: {category}")
        fields = {category + "-fcp-ms": r.get("FCP")}
        if category == "warm":
            fields.update({k + "-KiB": r.get(k) for k in ("Pss", "Rss")})
        return (category, r["sample"]), fields
    metric = r["metric"]
    if metric == "first-build-ms":
        # Later project builds have different cache states.
        return (metric, r["project"]), {metric: r.get("value")} if r["project"] == 0 else {}
    if metric == "size":
        sizes = {"package-bytes": r.get("package"), "binary-bytes": r.get("binary"),
                 "deb-bytes": r.get("deb" if profile == "tureen" else "package")}
        sizes.update({"installed-" + k + "-bytes": r.get("installed", {}).get(k)
                      for k in ("apparent", "allocated")})
        return (metric, None), sizes
    if metric == "storage":
        fields = {"storage-10-" + k + "-bytes": r.get("total", {}).get(k)
                  for k in ("apparent", "allocated")} if r["projects"] == 10 else {}
        return (metric, r["projects"]), fields
    if metric in BUILDS:
        return (metric, r["sample"]), {metric: r.get("value")}
    raise ValueError(f"unknown metric: {metric}")


def report(directory, runs=30):
    if runs < 30:
        raise ValueError("at least 30 runs required by protocol")
    samples = defaultdict(lambda: defaultdict(list))
    for profile in PROFILES:
        for suffix in ("", "-launch"):
            path = directory / f"{profile}{suffix}.jsonl"
            if not path.exists():
                continue
            seen = set()
            for line in path.read_text().splitlines():
                r = json.loads(line)
                key, fields = observations(r, suffix == "-launch", profile)
                if key in seen:
                    raise ValueError(f"{path.name}: duplicate {key}")
                seen.add(key)
                if "sample" in r and (type(r["sample"]) is not int or not 1 <= r["sample"] <= runs):
                    raise ValueError(f"{path.name}: unexpected sample ID {r['sample']}")
                for metric, value in fields.items():
                    if value is None:
                        continue
                    if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
                        raise ValueError(f"{path.name}: invalid {metric}")
                    samples[metric][profile].append(value)

    results = {}
    for metric in (*SERIES, *SINGLE):
        expected = runs if metric in SERIES else 1
        limit = LIMITS.get(metric)
        variants = samples[metric]
        row = {"expected": expected, "maxRatio": limit}
        for profile in PROFILES:
            values = variants[profile]
            row[profile] = summarize(values) if values else {"n": 0}
            row[profile]["missing"] = expected - len(values)
        comparisons = {}
        for competitor in PROFILES[1:]:
            left, right = variants["tureen"], variants[competitor]
            ratio = (row["tureen"]["median"] / row[competitor]["median"]
                     if left and right and row[competitor]["median"] else None)
            complete = len(left) == len(right) == expected
            if not complete:
                status = "insufficient data"
            elif ratio is None:
                status = "zero denominator"
            elif limit is None:
                status = "descriptive"
            else:
                status = "met" if ratio <= limit else "not met"
            comparisons[competitor] = {
                "medianRatio": ratio, "status": status,
                "differenceCi95": interval(left, right) if complete and expected >= 30 else None}
        results[metric] = dict(row, comparisons=comparisons)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--runs", type=int, default=30, help="registered post-warm-up sample count")
    args = parser.parse_args()
    print(json.dumps(report(args.directory, args.runs), indent=2, allow_nan=False))
