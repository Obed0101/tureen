#!/usr/bin/env python3
"""Verifiers for the Layer 0 flags of the C++ safety profile.

  check_hardening.py compile BUILD_DIR
      Reads BUILD_DIR/tureen-hardening.txt (what CMake says it applied) and
      BUILD_DIR/compile_commands.json. Fails if a first-party source was
      compiled without an applied flag or definition. Lists what is not
      available or was skipped, so nothing is dropped silently.
  check_hardening.py elf FILE...
      Fails if an ELF file lacks RELRO with BIND_NOW, a non-executable stack
      or the stack protector. Reports PIE without failing.

Requires readelf (binutils) for `elf`.
"""
import json
import re
import shlex
import subprocess
import sys
from pathlib import Path

FIRST_PARTY = ("/runtime/src/", "/runtime/apps/", "/cli/src/")
EXCLUDED = ("/generated/", "/_deps/")


def read_report(build):
    path = Path(build) / "tureen-hardening.txt"
    if not path.is_file():
        sys.exit(f"missing {path}: configure with the runtime CMakeLists.txt")
    applied, other = [], []
    for line in path.read_text().splitlines():
        line = line.strip()
        if line.startswith("applied flag "):
            applied.append(("flag", line[len("applied flag "):].split()))
        elif line.startswith("applied define "):
            applied.append(("define", [line[len("applied define "):].strip()]))
        elif line:
            other.append(line)
    return applied, other


def has_define(args, macro):
    # Toolchains can override directory definitions later in the command.
    name = macro.partition("=")[0]
    active = False
    options = iter(args)
    for arg in options:
        flag = arg[:2]
        if flag not in ("-D", "/D", "-U", "/U"):
            continue
        value = arg[2:] or next(options, "")
        if value.partition("=")[0] == name:
            active = flag[1] == "D" and value == macro
    return active


def check_compile(build):
    applied, other = read_report(build)
    ccdb = Path(build) / "compile_commands.json"
    if not ccdb.is_file():
        sys.exit(f"missing {ccdb}")
    units = 0
    missing = []
    for entry in json.loads(ccdb.read_text()):
        file = entry.get("file", "").replace("\\", "/")
        if not any(p in file for p in FIRST_PARTY) or any(p in file for p in EXCLUDED):
            continue
        args = entry.get("arguments") or shlex.split(entry["command"])
        units += 1
        for kind, items in applied:
            for item in items:
                ok = has_define(args, item) if kind == "define" else item in args
                if not ok:
                    missing.append(f"{file}: missing {item}")
    for kind, items in applied:
        print(f"applied {kind}: {' '.join(items)}")
    for line in other:
        print(line)
    print(f"checked {units} first-party compile commands")
    if units == 0:
        print("error: no first-party compile commands found", file=sys.stderr)
        return 1
    if missing:
        for m in sorted(set(missing)):
            print("error:", m, file=sys.stderr)
        return 1
    return 0


def readelf(args, path):
    return subprocess.run(["readelf", *args, path], capture_output=True, text=True, check=True).stdout


def check_elf(files):
    failed = False
    for path in files:
        problems = []
        headers = readelf(["-lW"], path)
        dynamic = readelf(["-dW"], path)
        symbols = readelf(["-sW"], path)
        header = readelf(["-hW"], path)
        if "GNU_RELRO" not in headers:
            problems.append("no GNU_RELRO segment")
        if not re.search(r"BIND_NOW|\(FLAGS_1\).*\bNOW\b", dynamic):
            problems.append("not linked with BIND_NOW (full RELRO)")
        stack = re.search(r"GNU_STACK\s+(?:0x[0-9a-fA-F]+\s+){5}([RWE]+)", headers)
        if stack is None or "E" in stack.group(1):
            problems.append("stack is executable or GNU_STACK is missing")
        if "__stack_chk_fail" not in symbols:
            problems.append("no __stack_chk_fail reference (stack protector)")
        pie = bool(re.search(r"Type:\s+DYN", header))
        print(f"{Path(path).name}: RELRO+NOW, NX, stack protector "
              f"{'FAIL' if problems else 'ok'}; PIE {'yes' if pie else 'no (reported only)'}")
        for p in problems:
            print(f"error: {path}: {p}", file=sys.stderr)
        failed = failed or bool(problems)
    return 1 if failed else 0


def main(argv):
    if len(argv) == 3 and argv[1] == "compile":
        return check_compile(argv[2])
    if len(argv) >= 3 and argv[1] == "elf":
        return check_elf(argv[2:])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
