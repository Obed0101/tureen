#!/usr/bin/env python3
"""Fail when an ELF binary needs a newer glibc than the supported floor.

    glibc_floor.py [--max 2.35] <binary>...

Reads versioned dynamic symbols with objdump and prints the newest GLIBC_
version each binary requires. The floor comes from the target matrix.
"""
import argparse
import re
import subprocess
import sys


def needed(path):
    out = subprocess.run(["objdump", "-T", path], check=True, capture_output=True, text=True).stdout
    found = {tuple(int(x) for x in m.split(".")) for m in re.findall(r"GLIBC_(\d+(?:\.\d+)+)", out)}
    return max(found) if found else (0,)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--max", default="2.35")
    p.add_argument("binaries", nargs="+")
    a = p.parse_args()
    floor = tuple(int(x) for x in a.max.split("."))
    bad = 0
    for b in a.binaries:
        v = needed(b)
        ok = v <= floor
        bad |= not ok
        print(f"{'ok' if ok else 'FAIL'} {b.rsplit('/', 1)[-1]}: needs GLIBC_{'.'.join(map(str, v))} (floor {a.max})")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
