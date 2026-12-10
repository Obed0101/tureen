"""Run one shard of the Linux parser campaign and retain a seed-relative delta."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

HARNESS = Path(__file__).resolve().parents[1] / "fuzz"


def run_target(binary, scratch, results, seconds, retain):
    name = binary.name.removeprefix("fuzz_")
    seeds = HARNESS / "corpus" / name
    discovered = scratch / "discovered"
    discovered.mkdir(parents=True)
    failures = results / "fuzz-failures" / name
    failures.mkdir(parents=True, exist_ok=True)
    flags = ["-max_len=4096", "-timeout=10", "-rss_limit_mb=2048", f"-artifact_prefix={failures}/"]
    log = scratch / "campaign.log"
    with log.open("w") as out:
        run = subprocess.run([binary, *flags, f"-max_total_time={seconds}", "-print_final_stats=1",
                              discovered, *([seeds] if seeds.is_dir() else [])],
                             stdout=out, stderr=subprocess.STDOUT, timeout=seconds + 60)
    output = log.read_text(errors="replace")
    if run.returncode:
        print(output[-4000:], file=sys.stderr)
        return f"FAIL campaign exit={run.returncode}"
    runs = re.search(r"stat::number_of_executed_units:\s+(\d+)", output)
    coverage = re.findall(r"\bcov: (\d+)", output)
    if not runs or not coverage:
        return "FAIL missing final statistics"
    stats = (f"seconds={seconds} executions={runs[1]} cov={coverage[-1]} "
             f"discoveries={sum(1 for _ in discovered.iterdir())}")
    if retain:
        merged = scratch / "merged"
        if seeds.is_dir():
            shutil.copytree(seeds, merged)
        else:
            merged.mkdir()
        baseline = set(merged.iterdir())
        # Start with the checked-in seeds. libFuzzer adds only inputs that
        # contribute new features; never write to the checkout or publish seeds twice.
        with (scratch / "merge.log").open("w") as out:
            merge = subprocess.run([binary, *flags, "-merge=1", merged, discovered],
                                   stdout=out, stderr=subprocess.STDOUT, timeout=120)
        if merge.returncode:
            return f"FAIL merge exit={merge.returncode} {stats}"
        delta = sorted(set(merged.iterdir()) - baseline)
        dest = results / "fuzz-deltas"
        dest.mkdir(exist_ok=True)
        with tarfile.open(dest / f"{name}.tar.gz", "w:gz") as archive:
            for entry in delta:
                archive.add(entry, arcname=entry.name)
        stats += f" delta={len(delta)}"
    return f"PASS {stats}"


def main(build, results, seconds):
    shard = int(os.getenv("FUZZ_SHARD", "0"))
    count = int(os.getenv("FUZZ_SHARDS", "1"))
    targets = sorted(p.stem for p in HARNESS.glob("fuzz_*.cpp"))
    if not (0 <= shard < count <= len(targets)) or seconds < 1:
        sys.exit("invalid shard or time limit")
    targets = targets[shard::count]
    outcomes = dict.fromkeys(targets, "NOT RUN")
    report = results / "fuzz.txt"

    def save():
        report.write_text("".join(f"{name}: {state}\n" for name, state in outcomes.items()))

    save()
    subprocess.run(["cmake", "--build", build, "--target", *targets], check=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        for name in targets:
            outcomes[name] = "INCOMPLETE"
            save()
            try:
                outcomes[name] = run_target(build / name, Path(tmp) / name, results, seconds,
                                            os.getenv("FUZZ_RETAIN_DELTA") == "1")
            except subprocess.TimeoutExpired:
                outcomes[name] = "FAIL wall-clock timeout"
            save()
            print(f"{name}: {outcomes[name]}", flush=True)
    return not all(status.startswith("PASS ") for status in outcomes.values())


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), int(sys.argv[3])))
