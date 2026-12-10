"""Materialize a worker-generated index without interpreting project build settings."""
import json
import os
import re
import shutil
import sys
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def regular(path, limit):
    require(not path.is_symlink() and path.is_file() and path.stat().st_size <= limit,
            "invalid or oversized worker file")
    return path


def fields(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), "duplicate JSON field")
    return result


def read_json(path):
    return json.loads(regular(path, 1 << 20).read_bytes(), object_pairs_hook=fields)


def entry_parts(entry):
    require(isinstance(entry, str) and len(entry.encode()) <= 1024
            and not re.search(r"[\x00-\x1f\x7f\\:]", entry), "invalid asset path")
    parts = entry.split("/")
    require(all(p and not p.startswith(".") for p in parts), "invalid asset component")
    return parts


def valid_version(version):
    return (len(version) <= 64 and re.fullmatch(r"[0-9][0-9a-zA-Z.-]*", version)
            and version.count(".") >= 2)


def resolve_lock(version, digest, original):
    require(valid_version(version) and re.fullmatch(r"[a-f0-9]{64}", digest), "invalid worker runtime pin")
    pin = dict(name="runtime", version=version, target="ios-arm64", profile="minimal",
               flavor="release", manifest=digest)
    require(type(original.get("lockfileVersion")) is int and original["lockfileVersion"] == 1
            and isinstance(original.get("runtimes"), list), "invalid project lockfile")
    for r in original["runtimes"]:
        require(all(re.fullmatch(r"[A-Za-z0-9._-]{1,32}", r[k]) and r[k] not in (".", "..")
                    for k in ("name", "profile", "flavor"))
                and re.fullmatch(r"(linux|windows|macos)-(arm64|x64)|ios-arm64", r["target"])
                and valid_version(r["version"]) and re.fullmatch(r"[a-f0-9]{64}", r["manifest"]),
                "invalid project lock entry")
    matches = [r for r in original["runtimes"] if
               (r["name"], r["target"], r["flavor"]) == ("runtime", "ios-arm64", "release")]
    require(not matches or matches == [pin], "project lock does not match the worker runtime")
    if not matches:
        original["runtimes"].append(pin)
    return json.dumps(original, ensure_ascii=False) + "\n"


def stage(dest):
    regular(Path("project/tureen.json"), 1 << 20)
    lock = Path("project/tureen.lock")
    original = read_json(lock) if os.path.lexists(lock) else {"lockfileVersion": 1, "runtimes": []}
    resolved = resolve_lock(os.environ["IOS_RUNTIME_VERSION"], os.environ["IOS_RUNTIME_MANIFEST_BLAKE3"], original)
    require(len(resolved.encode()) <= 1 << 20, "resolved lock too large")
    (dest / "tureen.lock").write_text(resolved, encoding="utf-8")

    index = read_json(Path("assets.json"))
    require(isinstance(index, list) and 0 < len(index) < 4096, "invalid asset index")
    web = dest / "web"
    web.mkdir()
    total = 0
    for i, row in enumerate(index):
        require(row["file"] == f"input-{i}", "unexpected worker input filename")
        source = regular(Path(row["file"]), 32 << 20)
        total += source.stat().st_size
        require(total <= 64 << 20, "oversized frontend")
        target = web.joinpath(*entry_parts(row["entry"]))
        target.parent.mkdir(parents=True, exist_ok=True)
        # Exclusive creation also rejects aliases on case-insensitive worker volumes.
        with source.open("rb") as src, target.open("xb") as dst:
            shutil.copyfileobj(src, dst)


if __name__ == "__main__":
    try:
        stage(Path(sys.argv[1]))
    except (AttributeError, KeyError, OSError, RecursionError, TypeError, ValueError):
        sys.exit("ios-worker: invalid job inputs or runtime pin")
