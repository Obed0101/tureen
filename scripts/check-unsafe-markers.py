#!/usr/bin/env python3
"""Checks the unsafe-marker rules of the C++ safety profile.

Normative text: specs/security/CPP_SAFETY_PROFILE.md#the-unsafe-marker.
Scans first-party native code (runtime/src, runtime/include, runtime/apps, cli/src) and
fails if:

  - a TUREEN_UNSAFE_BEGIN has no SAFETY: comment directly above it;
  - a BEGIN has no END, an END has no BEGIN, or regions nest;
  - a region is longer than MAX_REGION_LINES (no whole-file regions);
  - a suppression (NOLINT, a clang unsafe_buffer_usage pragma or a diagnostic
    pragma for it) appears outside a marked region;
  - a file has more regions than runtime/src/safety/unsafe_budget.txt allows.

The budget may go down freely. Raising it needs a pull request that explains
why and a code owner (.github/CODEOWNERS). Exit status 0 means pass.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCAN_DIRS = ["runtime/src", "runtime/include", "runtime/apps", "cli/src"]
SKIP_PARTS = {"generated"}
EXTENSIONS = {".h", ".hpp", ".c", ".cc", ".cpp", ".mm", ".m"}
BUDGET = ROOT / "runtime/src/safety/unsafe_budget.txt"
MAX_REGION_LINES = 60
# The macro definitions mention the pragma text by design.
DEFINITION_FILES = {"runtime/src/safety/unsafe.h"}

BEGIN = re.compile(r"^\s*TUREEN_UNSAFE_BEGIN\s*\(")
END = re.compile(r"^\s*TUREEN_UNSAFE_END\s*\(")
SUPPRESSION = re.compile(r"NOLINT|unsafe_buffer_usage|Wunsafe-buffer-usage")


def source_files():
    for d in SCAN_DIRS:
        base = ROOT / d
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.suffix in EXTENSIONS and path.is_file() and not SKIP_PARTS & set(path.parts):
                yield path


def comment_block_above(lines, index):
    """Text of the run of // comment lines directly above lines[index]."""
    text = []
    i = index - 1
    while i >= 0 and lines[i].lstrip().startswith("//"):
        text.append(lines[i])
        i -= 1
    return i + 1, "\n".join(reversed(text))


def check_file(path, rel, errors, marked_lines=None):
    """Returns the number of marked regions in the file."""
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    regions = []  # (comment_start, begin, end), zero-based line numbers
    open_begin = None
    open_comment = None
    for i, line in enumerate(lines):
        if BEGIN.match(line):
            if open_begin is not None:
                errors.append(f"{rel}:{i + 1}: TUREEN_UNSAFE_BEGIN inside the region begun at line {open_begin + 1}")
                continue
            start, text = comment_block_above(lines, i)
            if "SAFETY:" not in text:
                errors.append(f"{rel}:{i + 1}: TUREEN_UNSAFE_BEGIN without a SAFETY: comment directly above")
            open_begin, open_comment = i, start
        elif END.match(line):
            if open_begin is None:
                errors.append(f"{rel}:{i + 1}: TUREEN_UNSAFE_END without BEGIN")
                continue
            if i - open_begin + 1 > MAX_REGION_LINES:
                errors.append(f"{rel}:{open_begin + 1}: region is {i - open_begin + 1} lines; "
                              f"the limit is {MAX_REGION_LINES} (one function or less)")
            regions.append((open_comment, open_begin, i))
            open_begin = None
    if open_begin is not None:
        errors.append(f"{rel}:{open_begin + 1}: TUREEN_UNSAFE_BEGIN without END")
    if marked_lines is not None and not errors:
        for _, begin, end in regions:
            marked_lines.update(range(begin + 2, end + 1))  # one-based, strictly inside
    if rel in DEFINITION_FILES:
        return len(regions)
    for i, line in enumerate(lines):
        if not SUPPRESSION.search(line):
            continue
        # A suppression is allowed from the SAFETY comment through the line after END.
        if not any(start <= i <= end + 1 for start, _, end in regions):
            errors.append(f"{rel}:{i + 1}: suppression outside a TUREEN_UNSAFE region")
    return len(regions)


def read_budget(errors):
    budget = {}
    if not BUDGET.is_file():
        errors.append(f"missing budget file {BUDGET.relative_to(ROOT)}")
        return budget
    for n, raw in enumerate(BUDGET.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) != 2 or not parts[1].isdigit():
            errors.append(f"{BUDGET.name}:{n}: expected '<path> <count>'")
            continue
        budget[parts[0]] = int(parts[1])
    return budget


def main():
    errors = []
    budget = read_budget(errors)
    counts = {}
    for path in source_files():
        rel = path.relative_to(ROOT).as_posix()
        n = check_file(path, rel, errors)
        if n:
            counts[rel] = n
    for rel, n in sorted(counts.items()):
        allowed = budget.get(rel, 0)
        if n > allowed:
            errors.append(f"{rel}: {n} marked regions, budget {allowed}; raise the budget only with review")
    for rel, allowed in sorted(budget.items()):
        if counts.get(rel, 0) < allowed:
            print(f"note: {rel} has {counts.get(rel, 0)} regions, budget {allowed}; lower the budget")
    total = sum(counts.values())
    if errors:
        for e in errors:
            print("error:", e, file=sys.stderr)
        return 1
    print(f"unsafe markers: {total} regions in {len(counts)} files, all within budget")
    return 0


if __name__ == "__main__":
    sys.exit(main())
