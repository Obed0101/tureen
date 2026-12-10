#!/usr/bin/env python3
"""Lay out an unsigned release candidate from verified Linux release outputs.

    release_prepare.py --outputs <RELEASE_OUT> --tool <tureen-release> --out <dir>

The candidate holds a runtime origin (minimal and full, release flavor), the
collected deliverables, SHA256SUMS, release notes taken from CHANGELOG.md and
TO_SIGN.txt, which lists every file a maintainer signs offline with minisign.
Nothing here signs or publishes anything.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def notes(version):
    text = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
    for heading in (f"## [{version}]", "## [Unreleased]"):
        start = text.find(heading)
        if start >= 0:
            body = text[start + len(heading):]
            end = re.search(r"^## \[", body, re.M)
            return f"# Tureen {version}\n" + body[: end.start() if end else len(body)].rstrip() + "\n"
    sys.exit("CHANGELOG.md has no section for this release")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--outputs", required=True, help="release output directory with a linux/ subdirectory")
    p.add_argument("--tool", required=True, help="path to tureen-release")
    p.add_argument("--out", required=True)
    a = p.parse_args()
    linux = Path(a.outputs) / "linux"
    out = Path(a.out)
    if out.exists() and any(out.iterdir()):
        sys.exit("expected an empty candidate directory")
    out.mkdir(parents=True, exist_ok=True)

    cli = linux / "tureen"
    version = json.loads(subprocess.run([str(cli), "version", "--json"], check=True,
                                        capture_output=True, text=True).stdout)["version"]
    tag = os.environ.get("RELEASE_TAG")
    if tag and tag != f"v{version}":
        sys.exit("release tag does not match built runtime version")

    # The origin stores files by content; their manifest names must be the
    # names a project expects, so stage each profile under canonical names.
    notices = linux / "THIRD_PARTY_NOTICES.txt"
    origin = out / "origin"
    manifests = []
    for profile in ("minimal", "full"):
        stage = out / ".stage" / profile
        stage.mkdir(parents=True)
        shutil.copy2(linux / f"tureen-runtime-{profile}", stage / "tureen-runtime")
        shutil.copy2(notices, stage / "THIRD_PARTY_NOTICES.txt")
        os.chmod(stage / "tureen-runtime", 0o755)
        os.chmod(stage / "THIRD_PARTY_NOTICES.txt", 0o644)
        r = subprocess.run([a.tool, "runtime", "--version", version, "--target", "linux-x64", "--profile", profile,
                            "--flavor", "release", "--out", str(origin),
                            str(stage / "tureen-runtime"), str(stage / "THIRD_PARTY_NOTICES.txt")],
                           check=True, capture_output=True, text=True)
        manifests.append(Path(r.stdout.strip()))
    shutil.rmtree(out / ".stage")

    assets = out / "assets"
    shutil.copytree(linux, assets)
    files = sorted(p for p in out.rglob("*") if p.is_file())
    sums = "".join(f"{sha256(p)}  {p.relative_to(out).as_posix()}\n" for p in files)
    (out / "SHA256SUMS").write_text(sums, encoding="utf-8")
    (out / "RELEASE_NOTES.md").write_text(notes(version), encoding="utf-8")
    to_sign = [m.relative_to(out).as_posix() for m in manifests] + ["SHA256SUMS"]
    (out / "TO_SIGN.txt").write_text("".join(f"{x}\n" for x in to_sign), encoding="utf-8")
    print(json.dumps({"version": version, "files": len(files), "toSign": to_sign}))


if __name__ == "__main__":
    main()
