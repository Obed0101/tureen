#!/usr/bin/env python3
"""Render installers and package manifests from a release candidate.

    render.py --candidate <dir> --public-key <RW...> --base-url <url> --out <dir>
              [--runtime-origin <url>] [--repo-url <url>] [--commit <sha>]
              [--publish-dir <dir>] [--allow-unsigned]

The candidate is the layout written by runtime/ci/release_prepare.py. Every
version and hash in the output comes from its SHA256SUMS. By default the
renderer first checks SHA256SUMS.minisig with minisign and the given public
key, and re-hashes every listed file. --allow-unsigned renders a draft from
an unsigned candidate and marks the output with a DRAFT file.

Release assets are published flat: the download name of a candidate file is
its base name, so `assets/tureen` is served as `<base-url>/tureen`. With the
GitHub Releases convention, <base-url> is .../releases/download/v<version>
and the runtime origin is .../releases/download, because the CLI fetches
`<origin>/v<version>/<file>`. --publish-dir copies the flat set there.

Nothing here uploads or publishes anything.
"""
import argparse
import base64
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

ROOT = HERE.parent

# Candidate paths of the CLI per target.
CLI = {"linux-x64": "assets/tureen", "windows-x64": "assets/windows-x64/tureen.exe"}
NOTICES = "assets/THIRD_PARTY_NOTICES.txt"

# Template -> (output path, targets it needs).
TEMPLATES = [
    ("install.sh.in", "install.sh", []),
    ("install.ps1.in", "install.ps1", []),
    ("homebrew/tureen.rb.in", "homebrew/Formula/tureen.rb", ["linux-x64"]),
    ("aur/tureen-bin/PKGBUILD.in", "aur/tureen-bin/PKGBUILD", ["linux-x64"]),
    ("aur/tureen/PKGBUILD.in", "aur/tureen/PKGBUILD", ["source"]),
    ("nix/flake.nix.in", "nix/flake.nix", ["linux-x64"]),
    ("npm/package.json.in", "npm/package.json", []),
    ("npm/release.json.in", "npm/release.json", []),
    ("linux/tureen.spec.in", "linux/tureen.spec", ["linux-x64"]),
    ("linux/release.env.in", "linux/release.env", ["linux-x64"]),
    ("scoop/tureen.json.in", "scoop/tureen.json", ["windows-x64"]),
    ("winget/Tureen.Tureen.yaml.in", "winget/Tureen.Tureen.yaml", ["windows-x64"]),
    ("winget/Tureen.Tureen.installer.yaml.in", "winget/Tureen.Tureen.installer.yaml", ["windows-x64"]),
    ("winget/Tureen.Tureen.locale.en-US.yaml.in", "winget/Tureen.Tureen.locale.en-US.yaml", ["windows-x64"]),
]
COPIED = ["npm/bin/tureen.js", "linux/build-packages.sh"]
KEY = re.compile(r"RW[A-Za-z0-9+/]{54}")
# Values land in shell, PowerShell, Ruby, Nix and YAML strings.
SAFE_URL = re.compile(r"(https|http|file)://[A-Za-z0-9._~:/?#\[\]@!&()*+,;=%-]+")
VERSION = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?")


def die(msg):
    sys.exit(f"render: {msg}")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_sums(candidate):
    sums = {}
    for line in (candidate / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        m = re.fullmatch(r"([0-9a-f]{64})  (\S+)", line)
        if not m or m.group(2) in sums or ".." in m.group(2).split("/"):
            die(f"malformed SHA256SUMS line: {line!r}")
        sums[m.group(2)] = m.group(1)
    return sums


def verify(candidate, key, sums, allow_unsigned):
    sig = candidate / "SHA256SUMS.minisig"
    if sig.exists():
        r = subprocess.run(["minisign", "-V", "-q", "-P", key, "-m", str(candidate / "SHA256SUMS")])
        if r.returncode != 0:
            die("SHA256SUMS.minisig does not verify with the given public key")
    elif not allow_unsigned:
        die("SHA256SUMS.minisig is missing; sign the candidate first or pass --allow-unsigned for a draft")
    for rel, digest in sums.items():
        if sha256(candidate / rel) != digest:
            die(f"{rel} does not match SHA256SUMS")
    return sig.exists()


def version_of(sums):
    found = {m.group(1) for rel in sums if (m := re.match(r"origin/v([^/]+)/", rel))}
    if len(found) != 1 or not VERSION.fullmatch(next(iter(found))):
        die(f"expected one runtime origin version in SHA256SUMS, found {sorted(found)}")
    return found.pop()


def publish_set(candidate, sums):
    """Flat release asset name -> candidate path."""
    paths = list(sums) + ["SHA256SUMS"]
    paths += [p for p in ("SHA256SUMS.minisig",) if (candidate / p).exists()]
    paths += [f"{p}.minisig" for p in sums if p.endswith(".json") and p.startswith("origin/")
              and (candidate / f"{p}.minisig").exists()]
    flat = {}
    for p in paths:
        name = p.rsplit("/", 1)[-1]
        if name in flat:
            die(f"two candidate files would be published as {name}: {flat[name]} and {p}")
        flat[name] = p
    return flat


def fetched_deps():
    """URL and SHA-256 of the libraries runtime/cmake/deps.cmake fetches, for offline source builds."""
    text = (ROOT / "runtime/cmake/deps.cmake").read_text(encoding="utf-8")
    out = {}
    for name in ("zstd", "blake3"):
        m = re.search(r"FetchContent_Declare\(%s\s+URL (\S+)\s+URL_HASH SHA256=([0-9a-f]{64})" % name, text)
        if not m:
            die(f"cannot find the pinned {name} archive in deps.cmake")
        out[f"{name.upper()}_URL"], out[f"{name.upper()}_SHA256"] = m.groups()
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--candidate", required=True, type=Path)
    p.add_argument("--public-key", required=True, help="minisign public key (second line of the .pub file)")
    p.add_argument("--base-url", required=True, help="URL that serves the flat release assets")
    p.add_argument("--runtime-origin", help="runtime origin URL (default: base URL without /v<version>)")
    p.add_argument("--repo-url", default="https://example.com/tureen", help="project home and source repository")
    p.add_argument("--commit", help="source commit for the AUR source package")
    p.add_argument("--source-git", help="git URL of the sources (default: <repo-url>.git)")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--publish-dir", type=Path, help="copy the flat release assets here")
    p.add_argument("--allow-unsigned", action="store_true", help="render a draft from an unsigned candidate")
    a = p.parse_args()

    if not KEY.fullmatch(a.public_key):
        die("--public-key must be a minisign public key line (RW followed by 54 base64 characters)")
    base = a.base_url.rstrip("/")
    if not SAFE_URL.fullmatch(base):
        die("--base-url must be an http(s) or file URL without quotes or spaces")
    for name, url in (("--repo-url", a.repo_url), ("--runtime-origin", a.runtime_origin or "https://x"),
                      ("--source-git", a.source_git or "https://x")):
        if not SAFE_URL.fullmatch(url.rstrip("/")):
            die(f"{name} must be a URL without quotes, spaces or shell characters")
    if a.out.exists() and any(a.out.iterdir()):
        die("expected an empty output directory")
    candidate = a.candidate
    sums = read_sums(candidate)
    signed = verify(candidate, a.public_key, sums, a.allow_unsigned)
    version = version_of(sums)
    origin = a.runtime_origin or (base[: -len(f"/v{version}")] if base.endswith(f"/v{version}") else None)
    if not origin:
        die(f"--runtime-origin is required when the base URL does not end with /v{version}")
    flat = publish_set(candidate, sums)

    repo = a.repo_url.rstrip("/")
    values = {"VERSION": version, "BASE_URL": base, "RUNTIME_ORIGIN": origin.rstrip("/"),
              "PUBLIC_KEY": a.public_key, "REPO_URL": repo, "COMMIT": a.commit or "",
              "SOURCE_GIT": a.source_git or f"{repo}.git",
              # Package version syntaxes without '-': Debian and RPM sort '~' first, pacman needs '_'.
              "DEBVER": version.replace("-", "~"), "RPMVER": version.replace("-", "~"),
              "PKGVER": version.replace("-", "_")}
    if NOTICES not in sums:
        die(f"the candidate has no {NOTICES}")
    values["SHA256_NOTICES"] = sums[NOTICES]
    values["URL_NOTICES"] = f"{base}/{NOTICES.rsplit('/', 1)[-1]}"
    values.update(fetched_deps())
    targets = set()
    for target, rel in CLI.items():
        if rel in sums:
            targets.add(target)
            key = target.upper().replace("-", "_")
            digest = sums[rel]
            values[f"SHA256_{key}"] = digest
            values[f"SRI_{key}"] = "sha256-" + base64.b64encode(bytes.fromhex(digest)).decode()
            values[f"URL_{key}"] = f"{base}/{rel.rsplit('/', 1)[-1]}"
            values[f"PATH_{key}"] = rel
    if "linux-x64" not in targets:
        die("the candidate has no Linux CLI")
    if a.commit:
        if not re.fullmatch(r"[0-9a-f]{40}", a.commit):
            die("--commit must be a full commit SHA")
        targets.add("source")

    a.out.mkdir(parents=True, exist_ok=True)
    rendered, skipped = [], []
    for src, dst, needs in TEMPLATES:
        missing = [t for t in needs if t not in targets]
        if missing:
            skipped.append(f"{dst} (needs {', '.join(missing)})")
            continue
        text = (HERE / src).read_text(encoding="utf-8")
        text = re.sub(r"@([A-Z0-9_]+)@", lambda m: values.get(m.group(1), m.group(0)), text)
        left = re.findall(r"@[A-Z0-9_]+@", text)
        if left:
            die(f"{src}: unresolved placeholders {sorted(set(left))}")
        out = a.out / dst
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text, encoding="utf-8")
        if dst.endswith((".sh", ".js")):
            out.chmod(0o755)
        rendered.append(dst)
    for rel in COPIED:
        out = a.out / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(HERE / rel, out)
        rendered.append(rel)
    (a.out / "PUBLISH.txt").write_text("".join(f"{name}  {path}\n" for name, path in sorted(flat.items())),
                                       encoding="utf-8")
    if not signed:
        (a.out / "DRAFT").write_text("Rendered from an unsigned candidate. Render again after signing.\n",
                                     encoding="utf-8")
    if a.publish_dir:
        a.publish_dir.mkdir(parents=True, exist_ok=True)
        for name, path in flat.items():
            shutil.copy2(candidate / path, a.publish_dir / name)
    print(json.dumps({"version": version, "signed": signed, "targets": sorted(targets),
                      "rendered": rendered, "skipped": skipped, "assets": len(flat)}))


if __name__ == "__main__":
    main()
