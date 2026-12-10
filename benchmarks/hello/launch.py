"""Measure packaged processes under one X server; never flush host-wide caches."""
import json
import os
import queue
import re
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path


def descendants(pid):
    yield pid
    for thread in Path(f"/proc/{pid}/task").iterdir():
        for child in (thread / "children").read_text().split():
            yield from descendants(int(child))


def launch(exe, settle):
    marks = {}
    messages = queue.Queue()
    start = time.time_ns() / 1e6
    proc = subprocess.Popen(["stdbuf", "-oL", exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=dict(os.environ, TUREEN_CONSOLE="1"), start_new_session=True)
    def read():
        for line in proc.stdout:
            match = re.search(rb"BENCH_(LOAD|FCP) ([0-9.]+)", line)
            if match:
                messages.put((match[1].decode(), float(match[2])))
        messages.put(("EXIT", 0))

    reader = threading.Thread(target=read, daemon=True)
    reader.start()
    try:
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            try:
                key, value = messages.get(timeout=max(0.001, deadline-time.monotonic()))
            except queue.Empty:
                break
            if key == "EXIT":
                raise RuntimeError("host exited before measurement")
            marks[key] = value - start
            if key == "LOAD":
                deadline = time.monotonic() + (10 if settle else 2)
            if not settle and marks.keys() >= {"FCP", "LOAD"}:
                break
        if "LOAD" not in marks:
            raise RuntimeError("no load mark")
        if settle:
            pids = set(descendants(proc.pid))
            totals = {"Pss": 0, "Rss": 0}
            for pid in pids:
                raw = Path(f"/proc/{pid}/smaps_rollup")
                data = subprocess.check_output(["sudo", "-n", "cat", raw], text=True)
                for key in totals:
                    totals[key] += int(re.search(rf"^{key}:\s+(\d+) kB", data, re.M)[1])
            if pids != set(descendants(proc.pid)):
                raise RuntimeError("process tree changed during sample")
            marks.update(totals, processes=len(pids))
        return marks
    finally:
        if proc.poll() is None:
            os.killpg(proc.pid, signal.SIGTERM)
        proc.wait(timeout=10)
        reader.join(timeout=2)


if __name__ == "__main__":
    exe, host, count = sys.argv[1:]
    for sample in range(int(count) + 1):
        for category in ("first-uncontrolled", "warm"):
            row = launch(exe, settle=category == "warm")
            if sample:
                line = json.dumps(dict(row, category=category, sample=sample))
                with (Path(os.environ["raw"]) / f"{host}-launch.jsonl").open("a") as f:
                    print(line, file=f)
                print(f"SAMPLE {host}-launch {line}", flush=True)
