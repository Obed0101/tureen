#!/usr/bin/env python3
"""E9 checks and measurements for every CLI binary in OUT.

check:   fetch must print the expected BLAKE3 digest and write the payload;
         a flipped signature bit must exit 3; a server signed by another CA
         must fail before any output file is written.
startup: `--version`, RUNS runs after 5 warm-ups, wall time.
fetch:   end-to-end fetch (HTTPS, hash, verify, decompress, write), RUNS
         runs after 2 warm-ups, wall time (posix_spawn + wait4) and peak RSS
         (GNU time, one extra run per sample).
size:    raw and xz -9e; dynamic libraries (DT_NEEDED).
Usage: measure.py OUT_DIR FIXTURE_DIR RESULT_JSON RUNS
"""
import json
import lzma
import os
import statistics
import subprocess
import tempfile
import sys
import time

out_dir, fix, result_json, runs = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
URL = "https://localhost:8443/payload.zst"
read = lambda n: open(os.path.join(fix, n)).read().strip()
PUB, SIG, BADSIG, DIGEST = read("pub.hex"), read("sig.hex"), read("badsig.hex"), read("digest.hex")
PAYLOAD = open(os.path.join(fix, "payload.bin"), "rb").read()


def run(argv):
    t0 = time.monotonic_ns()
    p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out, err = p.communicate(timeout=60)
    t1 = time.monotonic_ns()
    return p.returncode, out.decode(), err.decode(), (t1 - t0) / 1e6


def run_rss(argv):
    t0 = time.monotonic_ns()
    pid = os.posix_spawn(argv[0], argv, os.environ,
                         file_actions=[(os.POSIX_SPAWN_OPEN, 1, "/dev/null", os.O_WRONLY, 0),
                                       (os.POSIX_SPAWN_OPEN, 2, "/dev/null", os.O_WRONLY, 0)])
    _, status, _ = os.wait4(pid, 0)
    t1 = time.monotonic_ns()
    return os.waitstatus_to_exitcode(status), (t1 - t0) / 1e6, peak_rss(argv)


# Peak RSS comes from GNU time, not from wait4 here: exec records the
# parent's memory high-water mark in the child, so a child of this Python
# process would report Python's peak. GNU time forks from a small process.
def peak_rss(argv):
    with tempfile.NamedTemporaryFile("r") as f:
        subprocess.run(["/usr/bin/time", "-f", "%M", "-o", f.name, *argv],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        return int(f.read().split()[-1])


def q(xs):
    xs = sorted(xs)
    return {"median": statistics.median(xs), "p95": xs[max(0, int(len(xs) * 0.95) - 1)], "min": xs[0]}


def needed(f):
    r = subprocess.run(["readelf", "-dW", f], capture_output=True, text=True).stdout
    return [l.split("[")[1].rstrip("]") for l in r.splitlines() if "(NEEDED)" in l]


results = {}
for name in sorted(os.listdir(out_dir)):
    exe = os.path.join(out_dir, name)
    if not os.access(exe, os.X_OK) or os.path.isdir(exe):
        continue
    data = open(exe, "rb").read()
    r = {"size": {"bytes": len(data), "xz": len(lzma.compress(data, preset=9 | lzma.PRESET_EXTREME))},
         "needed": needed(exe), "checks": {}}
    dst = os.path.join(fix, f"out-{name}")
    # Good fetch.
    if os.path.exists(dst):
        os.remove(dst)
    code, out, err, _ = run([exe, "fetch", URL, os.path.join(fix, "ca.pem"), PUB, SIG, dst])
    ok = code == 0 and f"blake3 {DIGEST}" in out and os.path.exists(dst) and open(dst, "rb").read() == PAYLOAD
    r["checks"]["good"] = {"ok": ok, "exit": code, "stdout": out[-300:], "stderr": err[-300:]}
    # Bad signature: must exit 3 and not write the output.
    bad = dst + ".bad"
    code, out, err, _ = run([exe, "fetch", URL, os.path.join(fix, "ca.pem"), PUB, BADSIG, bad])
    r["checks"]["bad_signature"] = {"ok": code == 3 and not os.path.exists(bad), "exit": code, "stderr": err[-200:]}
    # Untrusted server: wrong CA must fail before hashing.
    wrong = dst + ".wrongca"
    code, out, err, _ = run([exe, "fetch", URL, os.path.join(fix, "other.pem"), PUB, SIG, wrong])
    r["checks"]["untrusted_server"] = {"ok": code not in (0, 3) and "blake3" not in out and not os.path.exists(wrong),
                                       "exit": code, "stderr": err[-200:]}
    # Startup.
    for _ in range(5):
        run_rss([exe, "--version"])
    st = [run_rss([exe, "--version"]) for _ in range(runs)]
    r["startup_ms"] = q([s[1] for s in st])
    r["startup_rss_kib"] = q([s[2] for s in st])
    # End-to-end fetch.
    for _ in range(2):
        run_rss([exe, "fetch", URL, os.path.join(fix, "ca.pem"), PUB, SIG, dst])
    fe = [run_rss([exe, "fetch", URL, os.path.join(fix, "ca.pem"), PUB, SIG, dst]) for _ in range(runs)]
    r["fetch_exit_codes"] = sorted(set(f[0] for f in fe))
    r["fetch_ms"] = q([f[1] for f in fe])
    r["fetch_rss_kib"] = q([f[2] for f in fe])
    results[name] = r
    print(f"{name}: checks={ {k: v['ok'] for k, v in r['checks'].items()} } xz={r['size']['xz']} "
          f"start={r['startup_ms']['median']:.2f}ms fetch={r['fetch_ms']['median']:.1f}ms "
          f"rss={r['fetch_rss_kib']['median']}KiB needed={r['needed']}", flush=True)
json.dump(results, open(result_json, "w"), indent=2)
