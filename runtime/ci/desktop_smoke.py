#!/usr/bin/env python3
"""Desktop smoke test of the CLI on a hosted Windows or macOS runner.

  dev:   `tureen create`, `tureen dev --detach` against the WebView dev
         runtime, one agent command (`tureen snapshot`), `tureen session
         stop`, and an empty `tureen session list` afterwards.
  store: (--release and --key) lays out a signed origin with
         tureen-release and minisign, `tureen cache import`,
         `tureen cache verify`, `tureen build --offline` (the zip layout on
         Windows), the packaged executable's --version, and a corrupt blob
         found by `tureen cache verify`.

Usage: desktop_smoke.py --tureen T --dev-runtime D --work W
         [--release R --runtime RT --key K --notices N]
The key directory holds pub and sec from `minisign -G -W`; the CLI must be
built with -DTUREEN_TRUSTED_KEYS set to that public key.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
import zipfile

WINDOWS = sys.platform == "win32"
FAILED = []


def check(name, ok, detail=""):
    if not ok:
        FAILED.append(name)
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""), flush=True)
    return ok


def run(cmd, env=None, timeout=300):
    e = dict(os.environ)
    e.update(env or {})
    p = subprocess.run(cmd, env=e, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def tureen(*args, env=None, timeout=300):
    code, out, err = run([ARGS.tureen, *args, "--json"], env={**BASE_ENV, **(env or {})}, timeout=timeout)
    lines = out.strip().splitlines()
    try:
        doc = json.loads(lines[-1]) if lines else {}
    except ValueError:
        doc = {"raw": out}
    return code, doc, err


def fresh(path):
    shutil.rmtree(path, ignore_errors=True)
    os.makedirs(path)
    return path


def dev_smoke():
    print("== tureen create, dev --detach, snapshot, session stop", flush=True)
    proj = os.path.join(ARGS.work, "smoke-app")
    code, doc, err = tureen("create", proj)
    if not check("create vanilla app", code == 0, f"exit {code} {err.strip()[-300:]}"):
        return
    env = {"TUREEN_DEV_RUNTIME": ARGS.dev_runtime}
    code, doc, err = tureen("dev", "--detach", "--project", proj, env=env, timeout=180)
    session = doc.get("session", "")
    if not check("dev --detach starts a session", code == 0 and session, f"exit {code} {json.dumps(doc)[:300]} "
                 + err.strip()[-600:]):
        return
    code, doc, _ = tureen("session", "list", "--project", proj)
    listed = [s.get("session") for s in doc.get("sessions", [])]
    check("session list shows the session", code == 0 and session in listed, f"{listed}")
    snap, deadline = {}, time.monotonic() + 60
    while time.monotonic() < deadline:
        code, snap, err = tureen("snapshot", "--project", proj, "--session", session, timeout=60)
        if code == 0 and "Increment" in json.dumps(snap):
            break
        time.sleep(1)
    check("agent command: snapshot sees the app", code == 0 and "Increment" in json.dumps(snap),
          f"exit {code} {json.dumps(snap)[:300]} {err.strip()[-300:]}")
    code, doc, err = tureen("session", "stop", "--project", proj, "--session", session, timeout=60)
    check("session stop", code == 0, f"exit {code} {err.strip()[-300:]}")
    deadline, left = time.monotonic() + 30, None
    while time.monotonic() < deadline:
        code, doc, _ = tureen("session", "list", "--project", proj)
        left = [s.get("session") for s in doc.get("sessions", [])]
        if code == 0 and session not in left:
            break
        time.sleep(0.5)
    check("session gone after stop", left is not None and session not in left, f"{left}")


def store_smoke():
    print("== signed store, tureen build, cache verify", flush=True)
    _, out, _ = run([ARGS.tureen, "version", "--json"])
    version = json.loads(out.strip())["version"]
    target = ("windows-" if WINDOWS else "macos-" if sys.platform == "darwin" else "linux-") + "x64"
    origin = fresh(os.path.join(ARGS.work, "origin"))
    stage = fresh(os.path.join(ARGS.work, "bins"))
    exe = "tureen-runtime.exe" if WINDOWS else "tureen-runtime"
    shutil.copy2(ARGS.runtime, os.path.join(stage, exe))
    shutil.copy2(ARGS.notices, os.path.join(stage, "THIRD_PARTY_NOTICES.txt"))
    code, out, err = run([ARGS.release, "runtime", "--version", version, "--target", target, "--profile", "minimal",
                          "--flavor", "release", "--out", origin, os.path.join(stage, exe),
                          os.path.join(stage, "THIRD_PARTY_NOTICES.txt")])
    if not check("tureen-release lays out the origin", code == 0, f"exit {code} {err.strip()[-300:]}"):
        return
    manifest = out.strip().splitlines()[-1]
    code, _, err = run([ARGS.minisign, "-S", "-s", os.path.join(ARGS.key, "sec"), "-m", manifest,
                        "-t", "tureen smoke release"])
    if not check("minisign signs the manifest", code == 0, err.strip()[-300:]):
        return
    code, doc, err = tureen("cache", "import", origin)
    check("cache import verifies the signature", code == 0 and len(doc.get("imported", [])) == 1,
          f"exit {code} {json.dumps(doc)[:300]} {err.strip()[-300:]}")
    code, doc, _ = tureen("runtime", "list")
    check("runtime list", code == 0 and any(r.get("target") == target for r in doc.get("runtimes", [])),
          json.dumps(doc)[:300])
    code, doc, err = tureen("cache", "verify")
    check("cache verify", code == 0, f"exit {code} {json.dumps(doc)[:300]}")

    proj = os.path.join(ARGS.work, "smoke-app")
    out_dir = os.path.join(ARGS.work, "dist")
    code, doc, err = tureen("build", "--project", proj, "--offline", "--out", out_dir)
    if not check("tureen build --offline", code == 0, f"exit {code} {json.dumps(doc)[:300]} {err.strip()[-300:]}"):
        return
    art = doc.get("artifact", "")
    if WINDOWS:
        with zipfile.ZipFile(art) as z:
            names = sorted(z.namelist())
            slug = names[0].split("/")[0]
            ext = fresh(os.path.join(ARGS.work, "extract"))
            z.extractall(ext)
        check("zip layout", {f"{slug}/{slug}.exe", f"{slug}/{slug}.tpak", f"{slug}/THIRD_PARTY_NOTICES.txt"}
              <= set(names), " ".join(names))
        code, out, err = run([os.path.join(ext, slug, slug + ".exe"), "--version"], timeout=60)
        check("packaged executable --version", code == 0 and json.loads(out or "{}").get("profile") == "minimal",
              (out + err).strip()[-300:])

    blobs = os.path.join(BASE_ENV["TUREEN_HOME"], "store")
    picked = []
    for root, _, files in os.walk(blobs):
        picked += [os.path.join(root, f) for f in files if os.path.getsize(os.path.join(root, f)) > 4096]
    if check("store has blobs", bool(picked), blobs):
        blob = max(picked, key=os.path.getsize)
        os.chmod(blob, 0o644)
        with open(blob, "r+b") as f:
            f.seek(os.path.getsize(blob) // 2)
            b = f.read(1)
            f.seek(-1, 1)
            f.write(bytes([b[0] ^ 0xFF]))
        code, doc, _ = tureen("cache", "verify")
        check("cache verify finds a corrupt blob", code == 6 and (doc.get("error") or {}).get("code") == "E_STORE_CORRUPT",
              f"exit {code} {json.dumps(doc)[:300]}")


def main():
    global ARGS, BASE_ENV
    ap = argparse.ArgumentParser()
    ap.add_argument("--tureen", required=True)
    ap.add_argument("--dev-runtime", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--release")
    ap.add_argument("--runtime")
    ap.add_argument("--key")
    ap.add_argument("--notices")
    ap.add_argument("--minisign", default="minisign")
    ARGS = ap.parse_args()
    ARGS.work = os.path.abspath(ARGS.work)
    fresh(ARGS.work)
    BASE_ENV = {"TUREEN_HOME": os.path.join(ARGS.work, "home")}
    try:
        dev_smoke()
        if ARGS.release:
            store_smoke()
    finally:
        # Leave no session behind on a shared runner.
        tureen("session", "stop", timeout=60)
    print(f"desktop smoke: {'FAIL ' + ', '.join(FAILED) if FAILED else 'ok'}", flush=True)
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
