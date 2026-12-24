#!/usr/bin/env python3
"""Require clean compiler diagnostics and tidy checks outside approved boundaries.

  safety_report.py tidy-files BUILD_DIR ROOT
      Prints the first-party sources in BUILD_DIR/compile_commands.json,
      one per line, for clang-tidy.
  safety_report.py report ROOT LOG...
      Counts unique "file:line:col: warning: text [name]" lines from compiler
      and clang-tidy logs per first-party directory and per warning name.
      ROOT is the repository root.
"""
import collections
import json
import re
import runpy
import sys
from pathlib import Path

FIRST_PARTY = ("runtime/src/", "runtime/include/", "runtime/apps/", "cli/src/")
EXCLUDED = ("/generated/", "/_deps/")
WARNING = re.compile(r"^(?P<file>[^\s:][^:]*):(?P<line>\d+):(?P<col>\d+): warning: (?P<text>.*) \[(?P<name>[^\]\s]+)\]$")


def rel(path, root):
    p = Path(path)
    try:
        return p.resolve().relative_to(root).as_posix()
    except (ValueError, OSError):
        return path.replace("\\", "/")


def first_party(r):
    return r.startswith(FIRST_PARTY) and not any(e in "/" + r for e in EXCLUDED)


def tidy_files(build, root):
    root = Path(root).resolve()
    seen = set()
    for entry in json.loads((Path(build) / "compile_commands.json").read_text()):
        f = entry["file"]
        source = (Path(entry["directory"]) / f).resolve()
        r = rel(str(source), root)
        if first_party(r) and source.suffix in (".cpp", ".cc", ".cxx", ".mm"):
            seen.add(str(source))
    print("\n".join(sorted(seen)))
    return 0


def report(root, logs):
    root = Path(root).resolve()
    if not logs or any(not Path(log).is_file() for log in logs):
        print("Incomplete safety analysis: missing diagnostic log", file=sys.stderr)
        return 2
    unique = set()
    for log in logs:
        path = Path(log)
        for line in path.read_text(errors="replace").splitlines():
            m = WARNING.match(line)
            if not m:
                continue
            r = rel(m["file"], root)
            if first_party(r):
                unique.add((r, int(m["line"]), int(m["col"]), m["name"]))
    by_dir = collections.Counter(str(Path(r).parent) for r, _, _, _ in unique)
    by_name = collections.Counter(n for _, _, _, n in unique)
    print(f"Findings in first-party code (unique locations): {len(unique)}")
    print("\nPer directory")
    for d, n in sorted(by_dir.items()):
        print(f"{n:6d}  {d}")
    print("\nPer warning or check")
    for name, n in by_name.most_common():
        print(f"{n:6d}  {name}")
    # Keep artifacts actionable without publishing source excerpts, absolute
    # paths or diagnostic text that may contain local environment details.
    print("\nFirst-party locations")
    for source, line, column, name in sorted(unique):
        print(f"{source}:{line}:{column} [{name}]")
    markers = runpy.run_path(str(Path(__file__).resolve().parents[2] / "scripts/check-unsafe-markers.py"))
    marked = {}
    blocking = 0
    for source, line, column, name in sorted(unique):
        if source not in marked:
            marked[source] = set()
            if (root / source).is_file():
                markers["check_file"](root / source, source, [], marked[source])
        # Only ABI-specific tidy rules may be justified by a marker. Compiler,
        # analyzer and bugprone findings always block, including inside markers.
        boundary = name in {"cppcoreguidelines-pro-type-reinterpret-cast", "cppcoreguidelines-owning-memory"}
        if name == "cppcoreguidelines-pro-bounds-pointer-arithmetic":
            boundary = source in {"runtime/src/safety/checked.h", "runtime/src/modules/update_slots.h"}
        if name == "cppcoreguidelines-avoid-c-arrays":
            boundary = source == "runtime/src/core/ops.h"
        if boundary and line in marked[source]:
            continue
        blocking += 1
        print(f"Blocking: {source}:{line}:{column} [{name}]")
    print(f"\nBlocking first-party findings: {blocking}")
    return int(blocking > 0)


def main(argv):
    if len(argv) == 4 and argv[1] == "tidy-files":
        return tidy_files(argv[2], argv[3])
    if len(argv) >= 3 and argv[1] == "report":
        return report(argv[2], argv[3:])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
