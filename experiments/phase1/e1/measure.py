#!/usr/bin/env python3
"""E1 runtime measurements for one binary (Linux, run under a display).

startup: process spawn -> READY (two animation frames after load), CLOCK_MONOTONIC.
ram:     PSS of the process tree (UI + WebKit helper processes) 10 s after READY.
ipc:     page-side round-trip latency for 1000 sequential messages.
"""
import json
import os
import select
import signal
import statistics
import subprocess
import sys
import time


def run_once(binary, mode, timeout=30.0):
    env = dict(os.environ, TUREEN_BENCH=mode)
    start = time.monotonic_ns()
    p = subprocess.Popen([binary], env=env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         start_new_session=True)
    ready_ns, result, pss_kb = None, None, None
    deadline = time.monotonic() + timeout
    try:
        for line in lines_until(p, deadline):
            if line.startswith("READY "):
                ready_ns = int(line.split()[1])
                if mode == "ram":
                    time.sleep(10)
                    pss_kb = tree_pss_kb(p.pid)
                    break
            elif line.startswith("RESULT "):
                result = json.loads(line[7:])
    finally:
        kill_tree(p)
    return {
        "startup_ms": (ready_ns - start) / 1e6 if ready_ns else None,
        "pss_kb": pss_kb,
        "ipc": result,
    }


def lines_until(p, deadline):
    """Yield stdout lines until EOF or the deadline; never blocks past it."""
    buf = b""
    fd = p.stdout.fileno()
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            return
        ready, _, _ = select.select([fd], [], [], left)
        if not ready:
            return
        chunk = os.read(fd, 65536)
        if not chunk:
            return
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            yield line.decode(errors="replace")


def children_map():
    m = {}
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open(f"/proc/{pid}/stat") as f:
                ppid = int(f.read().rsplit(")", 1)[1].split()[1])
            m.setdefault(ppid, []).append(int(pid))
        except (OSError, IndexError, ValueError):
            pass
    return m


def tree(pid):
    m, out, todo = children_map(), [], [pid]
    while todo:
        x = todo.pop()
        out.append(x)
        todo.extend(m.get(x, []))
    return out


def tree_pss_kb(pid):
    total = 0
    for x in tree(pid):
        try:
            with open(f"/proc/{x}/smaps_rollup") as f:
                for line in f:
                    if line.startswith("Pss:"):
                        total += int(line.split()[1])
        except OSError:
            pass
    return total


def kill_tree(p):
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    for x in tree(p.pid):
        try:
            os.kill(x, signal.SIGKILL)
        except ProcessLookupError:
            pass
    p.wait()


def summarize(xs):
    xs = sorted(x for x in xs if x is not None)
    if not xs:
        return None
    return {"n": len(xs), "median": statistics.median(xs), "p95": xs[min(len(xs) - 1, int(len(xs) * 0.95))],
            "min": xs[0], "max": xs[-1]}


def main():
    binary, runs = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 30
    for _ in range(3):
        run_once(binary, "startup")  # warm-up: page cache, font cache
    startup = [run_once(binary, "startup")["startup_ms"] for _ in range(runs)]
    ram = [run_once(binary, "ram", timeout=40)["pss_kb"] for _ in range(5)]
    ipc = [run_once(binary, "ipc", timeout=60)["ipc"] for _ in range(5)]
    ipc = [x for x in ipc if x]
    out = {
        "binary": os.path.basename(binary),
        "startup_ms": summarize(startup),
        "startup_failures": sum(1 for x in startup if x is None),
        "pss_mb": summarize([x / 1024 for x in ram if x]),
        "ipc_mean_us": summarize([x["mean_us"] for x in ipc]),
        "ipc_p50_us": summarize([x["p50_us"] for x in ipc]),
        "ipc_p99_us": summarize([x["p99_us"] for x in ipc]),
    }
    print(json.dumps(out, indent=2))


if __name__ == "__main__":
    main()
