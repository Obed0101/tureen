#!/usr/bin/env python3
"""Add the verified Windows CLI to an unsigned release candidate.

    release_add_windows.py --candidate <dir> --windows <RELEASE_OUT>/windows

Copies tureen.exe and its SBOMs into assets/windows-x64/ and rewrites
SHA256SUMS in the format of release_prepare.py. Only an unsigned candidate is
accepted: changing SHA256SUMS would invalidate a signature.
"""
import argparse
import shutil
import sys
from pathlib import Path

from release_prepare import sha256


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--candidate", required=True, type=Path)
    p.add_argument("--windows", required=True, type=Path, help="Windows release output directory")
    a = p.parse_args()
    sums_path = a.candidate / "SHA256SUMS"
    if not sums_path.is_file():
        sys.exit("not a release candidate: SHA256SUMS is missing")
    if (a.candidate / "SHA256SUMS.minisig").exists():
        sys.exit("SHA256SUMS is already signed")
    files = sorted(p for p in a.windows.iterdir() if p.is_file() and p.name.startswith("tureen.exe"))
    if "tureen.exe" not in [p.name for p in files]:
        sys.exit("the Windows output has no tureen.exe")
    dest = a.candidate / "assets" / "windows-x64"
    if dest.exists():
        sys.exit("the candidate already has Windows assets")
    dest.mkdir(parents=True)
    lines = sums_path.read_text(encoding="utf-8").splitlines(keepends=True)
    for f in files:
        shutil.copy2(f, dest / f.name)
        lines.append(f"{sha256(dest / f.name)}  {(dest / f.name).relative_to(a.candidate).as_posix()}\n")
    lines.sort(key=lambda line: line.split("  ", 1)[1])
    sums_path.write_text("".join(lines), encoding="utf-8")
    print(f"added {len(files)} Windows files")


if __name__ == "__main__":
    main()
