#!/usr/bin/env python3
"""Phase 5 end-to-end check of runtime distribution on Linux.

Runs against a CLI built with -DTUREEN_TRUSTED_KEYS=<the test public key>:

  1. Lays out an origin with tureen-release (tureen-runtime and
     tureen-dev-runtime, release and dev flavors), signs the manifests with
     minisign and serves them over HTTPS on loopback with a private CA.
  2. Fetches into an empty store, then checks that tampered blobs,
     manifests, signatures and swapped manifests are refused (exit 6).
  3. Imports the same origin into a second store (air-gapped path).
  4. Builds runtime/apps/modules with `tureen build`: time, byte-identical
     rebuilds, an offline rebuild, the signing hook, and a self-test of the
     extracted app under Xvfb (the caller runs this script under xvfb-run).
     Also builds the native-extension hello example with a sidecar: checks the
     lockfile v2 flow, format 2 asset pack registry, staged sidecar layout,
     signing hooks for both targets and a packaged sidecar self-test.
  5. GC with three synthetic versions, a locked project and a size budget;
     `cache verify` on a corrupted blob; the dev runtime picked from the
     store by `tureen dev --probe`-style lookup.

Usage: dist_check.py --build <dir> --src <runtime dir> --work <dir> --res <dir> --key <dir>
The key directory holds pub and sec from `minisign -G -W`.
"""
from verify_binary import scan, scan_graph
import argparse
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import socketserver
import ssl
import subprocess
import sys
import tarfile
import threading
import time

ARGS = None
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""), flush=True)
    return ok


def run(cmd, env=None, cwd=None, timeout=300):
    e = dict(os.environ)
    if env:
        e.update(env)
    p = subprocess.run(cmd, env=e, cwd=cwd, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def tureen(*args, home, env=None, cwd=None):
    e = {"TUREEN_HOME": home, "TUREEN_CA_FILE": ARGS.ca}
    if env:
        e.update(env)
    code, out, err = run([ARGS.tureen, *args, "--json"], env=e, cwd=cwd)
    try:
        doc = json.loads(out.strip().splitlines()[-1]) if out.strip() else {}
    except (ValueError, IndexError):
        doc = {"raw": out}
    return code, doc, err


def sign(path, legacy=False):
    cmd = ["minisign", "-S", "-s", os.path.join(ARGS.key, "sec"), "-m", path, "-t", "tureen test release"]
    if legacy:
        cmd.insert(2, "-l")
    code, out, err = run(cmd)
    if code != 0:
        raise SystemExit(f"minisign failed: {err}")


def release(origin, version, flavor, files, legacy=False, profile="minimal"):
    code, out, err = run([ARGS.release, "runtime", "--version", version, "--target", "linux-x64",
                          "--profile", profile, "--flavor", flavor, "--out", origin, *files])
    if code != 0:
        raise SystemExit(f"tureen-release failed: {err}")
    manifest = out.strip()
    sign(manifest, legacy)
    return manifest


def make_ca(d):
    os.makedirs(d, exist_ok=True)
    ca_key, ca_crt = os.path.join(d, "ca.key"), os.path.join(d, "ca.crt")
    srv_key, srv_csr, srv_crt = (os.path.join(d, n) for n in ("srv.key", "srv.csr", "srv.crt"))
    ext = os.path.join(d, "ext.cnf")
    with open(ext, "w") as f:
        f.write("subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n")
    steps = [
        ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
         "-keyout", ca_key, "-out", ca_crt, "-days", "2", "-subj", "/CN=Tureen test CA"],
        ["openssl", "req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
         "-keyout", srv_key, "-out", srv_csr, "-subj", "/CN=localhost"],
        ["openssl", "x509", "-req", "-in", srv_csr, "-CA", ca_crt, "-CAkey", ca_key, "-CAcreateserial",
         "-out", srv_crt, "-days", "2", "-extfile", ext],
    ]
    for s in steps:
        code, _, err = run(s)
        if code != 0:
            raise SystemExit(f"openssl failed: {err}")
    return ca_crt, srv_crt, srv_key


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


def serve(root, crt, key):
    handler = lambda *a, **k: Quiet(*a, directory=root, **k)  # noqa: E731
    httpd = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(crt, key)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd, f"https://localhost:{httpd.server_address[1]}"


def sha256(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def fresh(path):
    shutil.rmtree(path, ignore_errors=True)
    os.makedirs(path)
    return path


def plugin_archive_layout(slug, plugin="hello", binary="hello-sidecar", target="linux-x64"):
    """Archive paths written by `tureen build` for the plugin example.

    Staging puts the executable at `<slug>/<slug>`; the executable directory
    is `<slug>`, and sidecars live under `<exe-dir>/sidecars/<plugin>/`.
    """
    exe_dir = slug
    return {
        "exe": f"{exe_dir}/{slug}",
        "tpak": f"{exe_dir}/{slug}.tpak",
        "sidecar": f"{exe_dir}/sidecars/{plugin}/{binary}",
        "main_sign": f"{exe_dir}/SIGNED-{target}",
        "sidecar_sign": f"{exe_dir}/sidecars/{plugin}/SIGNED-{target}",
    }


def tpak_info(path):
    """Returns (magic, format, registry object or None) of an asset pack."""
    with open(path, "rb") as f:
        data = f.read()
    magic = data[:8]
    fmt = int.from_bytes(data[8:12], "little")
    mlen = int.from_bytes(data[16:20], "little")
    off = 20 + mlen
    registry = None
    if fmt == 2:
        plen = int.from_bytes(data[off:off + 4], "little")
        registry = json.loads(data[off + 4:off + 4 + plen])
    return magic, fmt, registry


def main():
    global ARGS
    ap = argparse.ArgumentParser()
    for a in ("--build", "--src", "--work", "--res", "--key"):
        ap.add_argument(a, required=True)
    ap.add_argument("--full-runtime", help="tureen-runtime built with the full profile (Phase 6)")
    ap.add_argument("--example-sidecar", help="built tureen-example-hello-sidecar for the plugin build check")
    ARGS = ap.parse_args()
    W = fresh(ARGS.work)
    # A copy away from the build tree, so tureen-dev-runtime next to it does
    # not hide the store lookup.
    cli_dir = fresh(os.path.join(W, "cli"))
    ARGS.tureen = os.path.join(cli_dir, "tureen")
    shutil.copy2(os.path.join(ARGS.build, "tureen"), ARGS.tureen)
    ARGS.release = os.path.join(ARGS.build, "tureen-release")
    rt_bin = os.path.join(ARGS.build, "tureen-runtime")
    dev_bin = os.path.join(ARGS.build, "tureen-dev-runtime")
    scan_graph(ARGS.build)
    if ARGS.full_runtime:
        scan_graph(os.path.dirname(ARGS.full_runtime))
    scan(rt_bin)
    if ARGS.full_runtime:
        scan(ARGS.full_runtime)
    try:
        scan(dev_bin)
    except ValueError as exc:
        check("dev flavor rejected by marker scan", "TUREEN_DEV_SOCKET" in str(exc))
    else:
        check("dev flavor rejected by marker scan", False)
    version = json.loads(run([ARGS.tureen, "version", "--json"])[1].strip())["version"]
    summary = {"version": version}

    print("== origin and HTTPS server")
    ARGS.ca, crt, key = make_ca(os.path.join(W, "tls"))
    origin = fresh(os.path.join(W, "origin"))
    # Stripped copies: what a release would ship.
    stage = fresh(os.path.join(W, "bins"))
    for b in (rt_bin, dev_bin):
        run(["strip", "-o", os.path.join(stage, os.path.basename(b)), b])
        os.chmod(os.path.join(stage, os.path.basename(b)), 0o755)
    notices = os.path.join(stage, "THIRD_PARTY_NOTICES.txt")
    shutil.copy(os.path.join(ARGS.src, "NOTICES.txt"), notices)
    os.chmod(notices, 0o644)
    release(origin, version, "release", [os.path.join(stage, "tureen-runtime"), notices])
    release(origin, version, "dev", [os.path.join(stage, "tureen-dev-runtime")], legacy=True)
    if ARGS.full_runtime:
        full_dir = fresh(os.path.join(W, "bins-full"))
        full = os.path.join(full_dir, "tureen-runtime")
        run(["strip", "-o", full, ARGS.full_runtime])
        os.chmod(full, 0o755)
        release(origin, version, "release", [full, notices], profile="full")
    httpd, url = serve(origin, crt, key)
    check("https origin up", True, url.replace(str(httpd.server_address[1]), "<port>"))

    print("== fetch over HTTPS")
    home = os.path.join(W, "home")
    t0 = time.monotonic()
    code, doc, err = tureen("runtime", "fetch", "--origin", url, "--no-lock", home=home)
    fetch_ms = int((time.monotonic() - t0) * 1000)
    ok = code == 0 and all(r.get("downloaded") for r in doc.get("runtimes", []))
    check("fetch release+dev (prehashed and legacy signatures)", ok, f"exit {code}, {fetch_ms} ms {err.strip()[:300]}")
    rts = doc.get("runtimes", [])
    summary["fetch"] = {"ms": fetch_ms, "downloadedBytes": sum(r.get("downloadedBytes", 0) for r in rts),
                        "storeBytes": sum(r.get("bytes", 0) for r in rts)}
    code, doc, _ = tureen("runtime", "fetch", "--origin", url, "--no-lock", home=home)
    check("second fetch uses the store", code == 0 and not any(r.get("downloaded") for r in doc.get("runtimes", [])))
    code, doc, _ = tureen("cache", "verify", home=home)
    check("cache verify on a fresh store", code == 0 and doc.get("ok"))
    blobs = [os.path.join(r, f) for r, _, fs in os.walk(os.path.join(home, "store")) for f in fs]
    check("blobs are read-only", blobs and all(not (os.stat(b).st_mode & 0o222) for b in blobs))

    print("== tampering (each must fail with exit 6 and a clear error)")
    vdir = os.path.join(origin, "v" + version)
    man = os.path.join(vdir, "runtime-linux-x64-minimal-release.json")
    dev_man = os.path.join(vdir, "runtime-linux-x64-minimal-dev.json")
    pristine = fresh(os.path.join(W, "pristine"))
    shutil.copytree(vdir, os.path.join(pristine, "v"), dirs_exist_ok=True)

    def restore():
        shutil.rmtree(vdir)
        shutil.copytree(os.path.join(pristine, "v"), vdir)

    def expect_refused(name, code_want, err_want):
        h = fresh(os.path.join(W, "home-tamper"))
        code, doc, _ = tureen("runtime", "fetch", "--origin", url, "--no-lock", "--flavor", "release", home=h)
        got = (doc.get("error") or {}).get("code")
        stored = [f for _, _, fs in os.walk(os.path.join(h, "index")) for f in fs]
        check(name, code == code_want and got == err_want and not stored,
              f"exit {code}, {got}: {(doc.get('error') or {}).get('message', '')[:160]}")
        restore()

    with open(man) as f:
        ref = json.load(f)["files"][0]
    blob = ref["blake3"] + (".zst" if ref.get("zstd") else "")
    with open(os.path.join(vdir, blob), "r+b") as f:
        f.seek(200)
        b = f.read(1)
        f.seek(200)
        f.write(bytes([b[0] ^ 0xFF]))
    expect_refused("tampered blob", 6, "E_HASH_MISMATCH")
    with open(man) as f:
        text = f.read()
    with open(man, "w") as f:
        f.write(text.replace('"size":', '"size": ', 1))
    expect_refused("tampered manifest (one byte of whitespace)", 6, "E_SIGNATURE")
    with open(man + ".minisig") as f:
        lines = f.read().split("\n")
    lines[2] = lines[2] + " (edited)"
    with open(man + ".minisig", "w") as f:
        f.write("\n".join(lines))
    expect_refused("tampered trusted comment", 6, "E_SIGNATURE")
    os.remove(man + ".minisig")
    code, doc, _ = tureen("runtime", "fetch", "--origin", url, "--no-lock", "--flavor", "release",
                          home=fresh(os.path.join(W, "home-tamper")))
    check("missing signature", code == 5 and doc["error"]["code"] == "E_NOT_FOUND", f"exit {code}")
    restore()
    # A valid, signed manifest for another artifact served under this name.
    shutil.copy(dev_man, man)
    shutil.copy(dev_man + ".minisig", man + ".minisig")
    expect_refused("signed manifest of another artifact", 6, "E_MANIFEST_MISMATCH")
    # A manifest signed by a key the CLI does not trust.
    other = os.path.join(W, "other-key")
    fresh(other)
    run(["minisign", "-G", "-W", "-f", "-p", os.path.join(other, "pub"), "-s", os.path.join(other, "sec")])
    run(["minisign", "-S", "-s", os.path.join(other, "sec"), "-m", man, "-t", "evil"])
    expect_refused("signature by an untrusted key", 6, "E_SIGNATURE")
    code, doc, _ = tureen("runtime", "fetch", "--origin", "http://localhost:1/", "--no-lock",
                          home=fresh(os.path.join(W, "home-tamper")))
    check("plain http origin refused", code == 2 and doc["error"]["code"] == "E_INSECURE_ORIGIN")
    code, doc, _ = run([ARGS.tureen, "runtime", "fetch", "--origin", url, "--no-lock", "--json"],
                       env={"TUREEN_HOME": os.path.join(W, "home-noca"), "TUREEN_CA_FILE": ""})
    check("unknown CA refused", code == 5 and "E_NETWORK" in doc, f"exit {code}")

    print("== import (air-gapped)")
    home2 = os.path.join(W, "home-import")
    code, doc, _ = tureen("cache", "import", origin, home=home2)
    check("cache import", code == 0 and len(doc.get("imported", [])) == (3 if ARGS.full_runtime else 2), f"exit {code}")
    code, doc, _ = tureen("runtime", "fetch", "--offline", "--no-lock", home=home2)
    check("offline fetch after import", code == 0)

    print("== tureen build")
    proj = os.path.join(W, "modules")
    shutil.copytree(os.path.join(ARGS.src, "apps", "modules"), proj)
    os.remove(os.path.join(proj, "main.cpp"))
    out1, out2 = os.path.join(W, "out1"), os.path.join(W, "out2")
    env = {"SOURCE_DATE_EPOCH": "1700000000"}
    dev_home = fresh(os.path.join(W, "dev-only"))
    code, dev, _ = tureen("runtime", "fetch", "--flavor", "dev", "--no-lock", "--origin", url, home=dev_home)
    seeded = code == 0 and [r["flavor"] for r in dev.get("runtimes", [])] == ["dev"]
    refused_out = Path(W) / "refused"
    code, doc, _ = tureen("build", "--project", proj, "--offline", "--out", str(refused_out), home=dev_home)
    check("offline build refuses a signed dev-only store without writing a package",
          seeded and code == 9 and doc.get("error", {}).get("code") == "E_NOT_IN_STORE"
          and not any(p.is_file() for p in refused_out.rglob("*")), f"exit {code}")
    code, doc, err = tureen("build", "--project", proj, "--out", out1, "--origin", url, home=home, env=env)
    check("build linux-x64 tar.gz", code == 0, f"exit {code} {err.strip()[:300]} {doc.get('error', '')}")
    if code != 0:
        return finish(summary, httpd)
    art1 = doc["artifact"]
    summary["build"] = {"bytes": doc["bytes"], "assets": doc["assets"], "timing": doc["timing"]}
    check("build under 5 s", doc["timing"]["totalMs"] < 5000, f"{doc['timing']['totalMs']} ms")
    with open(os.path.join(proj, "tureen.lock")) as f:
        lock = json.load(f)
    check("build wrote tureen.lock", any(r["flavor"] == "release" for r in lock["runtimes"]))
    code, doc, _ = tureen("build", "--project", proj, "--out", out2, "--offline", home=home, env=env)
    art2 = doc.get("artifact", "")
    same = code == 0 and sha256(art1) == sha256(art2)
    check("rebuild offline is byte-identical", same, f"sha256 {sha256(art1)[:16]}")
    summary["build"]["sha256"] = sha256(art1)
    with tarfile.open(art1) as t:
        names = sorted(t.getnames())
        members = {m.name: m for m in t.getmembers()}
        ext = fresh(os.path.join(W, "extract"))
        t.extractall(ext, filter="data")
    slug = names[0].split("/")[0]
    exe = f"{slug}/{slug}"
    check("archive layout", f"{slug}/{slug}.tpak" in names and exe in names
          and f"{slug}/THIRD_PARTY_NOTICES.txt" in names, " ".join(names))
    magic, fmt, _ = tpak_info(os.path.join(ext, exe + ".tpak"))
    check("app without plugins writes a format 1 asset pack", magic == b"TUREENPK" and fmt == 1, f"{magic!r} {fmt}")
    check("executable mode, fixed owner and mtime",
          members[exe].mode & 0o111 and members[exe].uid == 0 and members[exe].mtime == 1700000000)
    scan(os.path.join(ext, exe))
    check("packaged assets pass release scan", run([ARGS.release, "verify-pack", os.path.join(ext, exe + ".tpak")])[0] == 0)
    rc, log, err = run([sys.executable, os.path.join(ARGS.src, "ci", "sockets.py"), os.path.join(ext, exe)])
    check("packaged reference app has no sampled network listeners", rc == 0, log.strip() or err[-300:])
    code, out, _ = run([os.path.join(ext, exe), "--version"])
    check("tureen-runtime --version", code == 0 and json.loads(out)["profile"] == "minimal", out.strip())
    summary["runtimeVersion"] = json.loads(out) if code == 0 else None
    code, out, err = run([os.path.join(ext, exe)], env={"TUREEN_SELFTEST": "1", "TUREEN_CONSOLE": "1",
                                                          "TUREEN_WATCHDOG_MS": "60000"}, timeout=300)
    rep = [line[9:] for line in out.splitlines() if line.startswith("SELFTEST ")]
    st = json.loads(rep[-1]) if rep else {}
    check("minimal release rejects dev operations", has_dev_denials(st))
    check("packaged app self-test (Xvfb)", code == 0 and st.get("ok"),
          f"exit {code}, {sum(1 for c in st.get('results', []) if c['ok'])}/{len(st.get('results', []))} checks"
          + ("" if code == 0 else " " + (err + out).strip()[-600:]))
    summary["selftest"] = st
    # The signing hook sees the staged executable and its changes land in the archive.
    hook = "printf signed > \"$(dirname \"$1\")/SIGNED-$TUREEN_SIGN_TARGET\"; test -x"
    code, doc, _ = tureen("build", "--project", proj, "--out", os.path.join(W, "out3"), "--offline",
                          "--sign-command", hook, home=home, env=env)
    signed_names = tarfile.open(doc["artifact"]).getnames() if code == 0 else []
    check("--sign-command", code == 0 and doc.get("signed") and f"{slug}/SIGNED-linux-x64" in signed_names)
    code, doc, _ = tureen("build", "--project", proj, "--offline", "--sign-command", "false", home=home)
    check("failing --sign-command", code != 0 and doc["error"]["code"] == "E_SIGN_FAILED")
    # Cross-target packaging from Linux (the runtime for the target must be in the store).
    code, doc, _ = tureen("build", "--project", proj, "--target", "windows-x64", "--offline", home=home)
    check("windows-x64 without its runtime", code == 9 and doc["error"]["code"] == "E_NOT_IN_STORE")

    print("== tureen build with a sidecar plugin")
    if ARGS.example_sidecar:
        hello_src = os.path.join(os.path.dirname(ARGS.src), "examples", "native-extensions", "hello")
        papp = os.path.join(W, "plugin-hello")
        shutil.copytree(hello_src, papp,
                        ignore=shutil.ignore_patterns("tureen.lock", "prebuilt", "__pycache__", ".tureen"))
        ppkg = os.path.join(papp, "plugins", "hello")
        os.makedirs(os.path.join(ppkg, "prebuilt", "linux-x64"))
        pbin = os.path.join(ppkg, "prebuilt", "linux-x64", "hello-sidecar")
        shutil.copy2(ARGS.example_sidecar, pbin)
        os.chmod(pbin, 0o755)
        code, doc, err = tureen("plugin", "lock", "--project", papp, home=home)
        check("plugin lock writes tureen.lock v2", code == 0 and doc.get("lockfileVersion") == 2,
              f"exit {code} {err.strip()[:200]} {doc.get('error', '')}")
        code, doc, err = tureen("plugin", "verify", "--project", papp, home=home)
        check("plugin verify accepts the locked package", code == 0 and doc.get("verified") == 1,
              f"exit {code} {err.strip()[:200]}")
        pout = os.path.join(W, "out-plugin")
        code, doc, err = tureen("build", "--project", papp, "--out", pout, "--offline",
                                "--sign-command", hook, home=home, env=env)
        check("plugin build succeeds with --sign-command",
              code == 0 and doc.get("signed") and len(doc.get("plugins", [])) == 1,
              f"exit {code} {err.strip()[:300]} {doc.get('error', '')}")
        if code == 0:
            part = doc["artifact"]
            with tarfile.open(part) as t:
                pnames = sorted(t.getnames())
                pmembers = {m.name: m for m in t.getmembers()}
                pext = fresh(os.path.join(W, "extract-plugin"))
                t.extractall(pext, filter="data")
            pslug = pnames[0].split("/")[0]
            playout = plugin_archive_layout(pslug)
            psidecar = playout["sidecar"]
            check("plugin archive layout",
                  playout["exe"] in pnames and playout["tpak"] in pnames and psidecar in pnames,
                  " ".join(pnames))
            check("plugin sidecar is executable and both sign targets ran",
                  psidecar in pmembers and pmembers[psidecar].mode & 0o111
                  and playout["main_sign"] in pnames and playout["sidecar_sign"] in pnames,
                  " ".join(n for n in pnames if "SIGNED" in n))
            magic, fmt, registry = tpak_info(os.path.join(pext, playout["tpak"]))
            plug = (registry or {}).get("plugins", [])
            check("plugin app writes a format 2 asset pack with the registry",
                  magic == b"TUREENPK" and fmt == 2 and len(plug) == 1
                  and plug[0].get("name") == "hello"
                  and plug[0].get("binary") == "sidecars/hello/hello-sidecar"
                  and "ops" in plug[0] and plug[0].get("minRuntime") == "0.6.0",
                  f"{magic!r} {fmt} {str(registry)[:200]}")
            # Self-test runs the packaged executable at <extracted>/<slug>/<slug>.
            rc, out, err = run([os.path.join(pext, playout["exe"])],
                               env={"TUREEN_SELFTEST": "1", "TUREEN_CONSOLE": "1",
                                    "TUREEN_WATCHDOG_MS": "60000"}, timeout=300)
            rep = [line[9:] for line in out.splitlines() if line.startswith("SELFTEST ")]
            pst = json.loads(rep[-1]) if rep else {}
            check("packaged sidecar app self-test (Xvfb)",
                  rc == 0 and pst.get("ok") and pst.get("app") == "native-extension-hello",
                  f"exit {rc}, {out[-400:]} {err[-300:]}")
    else:
        check("plugin build check skipped (no --example-sidecar)", False)

    print("== dev runtime from the store")
    code, doc, _ = tureen("doctor", "--project", proj, home=home, env={"TUREEN_DEV_RUNTIME": ""})
    rt_check = [c for c in doc.get("checks", []) if c.get("id") == "runtime"]
    check("doctor finds tureen-dev-runtime in the store", rt_check and rt_check[0].get("status") == "ok",
          (rt_check[0].get("message", "") if rt_check else json.dumps(doc)[:200]))
    code, doc, _ = tureen("runtime", "fetch", "--project", proj, "--offline", home=home)
    with open(os.path.join(proj, "tureen.lock")) as f:
        lock = json.load(f)
    check("runtime fetch --project locks both flavors", code == 0 and
          sorted(r["flavor"] for r in lock["runtimes"]) == ["dev", "release"])

    print("== GC with a budget")
    gco = fresh(os.path.join(W, "origin-gc"))
    home3 = os.path.join(W, "home-gc")
    for i, v in enumerate(("0.4.8", "0.4.9", version)):
        p = os.path.join(W, f"tureen-runtime-{v}")
        os.makedirs(p, exist_ok=True)
        with open(os.path.join(p, "tureen-runtime"), "wb") as f:
            f.write(os.urandom(3 << 20))  # incompressible, 3 MiB
        os.chmod(os.path.join(p, "tureen-runtime"), 0o755)
        release(gco, v, "release", [os.path.join(p, "tureen-runtime")])
    for v in ("0.4.8", "0.4.9", version):
        tureen("runtime", "fetch", "--origin", gco, "--version", v, "--flavor", "release", "--no-lock", home=home3)
    gproj = os.path.join(W, "gc-project")
    shutil.copytree(proj, gproj, ignore=shutil.ignore_patterns("tureen.lock", ".tureen", "release"))
    code, _, _ = tureen("runtime", "fetch", "--origin", gco, "--version", "0.4.8", "--flavor", "release",
                        "--project", gproj, home=home3)
    check("project locks 0.4.8", code == 0)
    code, st, _ = tureen("cache", "status", home=home3)
    before = st.get("bytes", 0)
    code, doc, _ = tureen("cache", "gc", "--dry-run", home=home3)
    check("gc --dry-run keeps everything on disk", code == 0 and tureen("cache", "status", home=home3)[1].get("bytes") == before)
    code, doc, _ = tureen("cache", "gc", home=home3)
    removed = sorted(r["version"] for r in doc.get("removed", []))
    check("gc keeps the locked and the latest versions", removed == ["0.4.9"], f"removed {removed}")
    code, doc, _ = tureen("cache", "gc", "--keep-latest", "0", "--max-size", "1MiB", home=home3)
    removed = sorted(r["version"] for r in doc.get("removed", []))
    check("gc --max-size never drops a locked runtime", removed == [version] and doc.get("overBudget"),
          f"removed {removed}, overBudget {doc.get('overBudget')}")
    code, doc, _ = tureen("build", "--project", gproj, "--offline", "--skip-frontend", home=home3)
    # The synthetic runtime is not an executable; the build only needs the store to still hold it.
    check("offline build after gc still finds the locked runtime", code == 0, f"exit {code} {doc.get('error', '')}")
    code, st, _ = tureen("cache", "status", home=home3)
    summary["gc"] = {"bytesBefore": before, "bytesAfter": st.get("bytes")}
    # Automatic GC after a download over budget: drops the unlocked runtime,
    # keeps the locked one and the one just fetched.
    tureen("cache", "budget", "4MiB", home=home3)
    tureen("runtime", "fetch", "--origin", gco, "--version", version, "--flavor", "release", "--no-lock", home=home3)
    code, doc, _ = tureen("runtime", "fetch", "--origin", gco, "--version", "0.4.9", "--flavor", "release",
                          "--no-lock", home=home3)
    g = (doc.get("runtimes") or [{}])[0].get("gc", {})
    removed = sorted(r["version"] for r in g.get("removed", []))
    left = sorted(r["version"] for r in tureen("runtime", "list", home=home3)[1].get("runtimes", []))
    check("download over budget triggers gc", code == 0 and removed == [version] and left == ["0.4.8", "0.4.9"],
          f"removed {removed}, left {left}")

    print("== cache verify on a corrupted blob")
    for blob in [os.path.join(r, f) for r, _, fs in os.walk(os.path.join(home, "store")) for f in fs]:
        os.chmod(blob, 0o644)
        with open(blob, "r+b") as f:
            f.seek(os.path.getsize(blob) // 2)
            b = f.read(1)
            f.seek(-1, 1)
            f.write(bytes([b[0] ^ 0xFF]))
    code, doc, _ = tureen("build", "--project", proj, "--offline", home=home)
    check("build refuses a corrupt store blob", code == 6 and (doc.get("error") or {}).get("code") == "E_STORE_CORRUPT",
          f"exit {code} {(doc.get('error') or {}).get('code')}")
    code, doc, _ = tureen("cache", "verify", home=home)
    check("cache verify finds and removes the corrupt blobs", code == 6 and doc["error"]["code"] == "E_STORE_CORRUPT",
          f"exit {code}")
    code, doc, _ = tureen("build", "--project", proj, "--offline", home=home)
    check("offline build then reports the missing runtime", code == 9 and doc["error"]["code"] == "E_NOT_IN_STORE",
          (doc.get("error") or {}).get("message", "")[:160])
    code, doc, _ = tureen("build", "--project", proj, "--origin", url, "--out", os.path.join(W, "out4"), home=home,
                          env=env)
    check("online build repairs the store and gives the same bytes",
          code == 0 and sha256(doc["artifact"]) == sha256(art1), f"exit {code}")
    if ARGS.full_runtime:
        full_profile(W, url, home, env, summary)
    return finish(summary, httpd)


def has_dev_denials(report):
    return any(r.get("name") == "noDevOps" and r.get("ok") is True for r in report.get("results", []))


def full_profile(W, url, home, env, summary):
    """Phase 6: package the todo app on the full-profile runtime and run its
    self-test from the archive, with the GUI session's desktop services."""
    print("== full profile (Phase 6 modules)")
    tproj = os.path.join(W, "todo")
    shutil.copytree(os.path.join(ARGS.src, "apps", "todo"), tproj)
    os.remove(os.path.join(tproj, "main.cpp"))
    code, doc, err = tureen("build", "--project", tproj, "--profile", "full", "--origin", url,
                           "--out", os.path.join(W, "out-todo"), home=home, env=env)
    check("tureen build --profile full", code == 0 and doc.get("runtime", {}).get("profile") == "full",
          f"exit {code} {doc.get('runtime', {}).get('profile')} {(doc.get('error') or {}).get('message', '')[:160]}")
    if code != 0:
        return
    ext = fresh(os.path.join(W, "extract-todo"))
    with tarfile.open(doc["artifact"]) as t:
        names = t.getnames()
        t.extractall(ext, filter="data")
    slug = names[0].split("/")[0]
    exe = os.path.join(ext, slug, slug)
    scan(exe)
    check("full profile assets pass release scan", run([ARGS.release, "verify-pack", exe + ".tpak"])[0] == 0)
    first_start_check(W, os.path.dirname(exe), slug, home)
    code, out, _ = run([exe, "--version"])
    check("packaged runtime reports the full profile", code == 0 and json.loads(out)["profile"] == "full",
          out.strip())
    code, out, err = run(["dbus-run-session", "--", "/usr/bin/python3", os.path.join(ARGS.src, "ci", "gui_session.py"), exe],
                         env={"TUREEN_SELFTEST": "1", "TUREEN_CONSOLE": "1", "TUREEN_WATCHDOG_MS": "120000",
                              "TUREEN_CHECK_SOCKETS": "1"},
                         timeout=300)
    rep = [line[9:] for line in out.splitlines() if line.startswith("SELFTEST ")]
    st = json.loads(rep[-1]) if rep else {}
    check("full release rejects dev operations", has_dev_denials(st))
    check("full release has no unexpected sampled listeners", code == 0 and "listening TCP/UDP sockets: 0" in out,
          out.partition("processes seen: ")[2].strip() or err[-300:])
    check("packaged todo self-test on the full profile", code == 0 and st.get("ok"),
          f"exit {code}, {sum(1 for c in st.get('results', []) if c['ok'])}/{len(st.get('results', []))} checks"
          + ("" if code == 0 else " " + (err + out).strip()[-600:]))
    summary["fullProfile"] = {"selftest": st}
    # The minimal runtime refuses an app that needs module settings.
    dproj = os.path.join(W, "desktop")
    shutil.copytree(os.path.join(ARGS.src, "apps", "desktop"), dproj)
    os.remove(os.path.join(dproj, "main.cpp"))
    code, doc, _ = tureen("build", "--project", dproj, "--offline",
                          "--out", os.path.join(W, "out-desktop-min"), home=home, env=env)
    if code == 0:
        with tarfile.open(doc["artifact"]) as t:
            dnames = t.getnames()
            dext = fresh(os.path.join(W, "extract-desktop-min"))
            t.extractall(dext, filter="data")
        dslug = dnames[0].split("/")[0]
        code2, out2, err2 = run([os.path.join(dext, dslug, dslug)], env={"TUREEN_SELFTEST": "1"}, timeout=60)
        check("minimal runtime refuses module settings", code2 != 0 and "minimal profile" in (err2 + out2),
              (err2 + out2).strip()[-200:])
    else:
        check("minimal runtime refuses module settings", False, f"build exit {code}")


def first_start_check(work, packaged_dir, name, home):
    """Launch the base entry point; only slot A has the page that reports 1.1.0."""
    base = Path(work) / "health-check"
    shutil.copytree(packaged_dir, base)
    base.chmod(0o700)
    trial, current = base / ".tureen-trial", base / ".tureen-current"

    def check_launch(label, rollback):
        rc, out, err = run([base / name], env={"TUREEN_SELFTEST": "1", "TUREEN_WATCHDOG_MS": "10000"}, timeout=45)
        reports = [json.loads(s[9:]) for s in out.splitlines() if s.startswith("SELFTEST ")]
        check(label, rc == 0 and reports == [{"ok": True, "version": "1.1.0"}] and not trial.is_symlink()
              and current.is_symlink() and os.readlink(current) == ".tureen-slot-a"
              and ("health check failed" in err) == rollback, f"exit {rc}, reports {reports}, {err[-200:]}")

    project = Path(work) / "trial-project"
    web = project / "web"
    web.mkdir(parents=True)
    for slot, version, entry in ((".tureen-slot-a", "1.1.0", "index.html"),
                                 (".tureen-slot-b", "1.2.0", "__tureen/missing.html")):
        candidate = base / slot
        shutil.copytree(packaged_dir, candidate)
        app_id = "dev.tureen.samples.todo"
        manifest = {"app": {"id": app_id, "name": "Trial", "version": version}, "frontend": {"root": "web"},
                    "windows": [{"label": "main", "url": "/" + entry}],
                    "capabilities": [{"id": "main", "windows": ["main"], "permissions": ["app:read"]}]}
        (project / "tureen.json").write_text(json.dumps(manifest))
        page = web / entry
        page.parent.mkdir(exist_ok=True)
        page.write_text('<!DOCTYPE html><script src="/report.js"></script>')
        (web / "report.js").write_text("""
addEventListener("load", () => setTimeout(async () => {
  const app = await window.__tureen.invoke("app.getInfo");
  await window.__tureen.invoke("test.report", {ok: true, version: app.version});
}, 100));
""")
        rc, doc, _ = tureen("build", "--offline", "--profile", "full", "--project", str(project),
                            "--out", str(project / "out"), home=home)
        if not check("build trial " + version, rc == 0, str(doc.get("error", ""))):
            return
        with tarfile.open(doc["artifact"]) as archive:
            pack, = (m for m in archive.getmembers() if m.name.endswith(".tpak"))
            (candidate / (name + ".tpak")).write_bytes(archive.extractfile(pack).read())
        (candidate / ".tureen-identity").write_text(f"{app_id}\n{version}\n")
        # Slot B contains its declared entry, but the reserved route returns 404.
        rc, _, _ = run([candidate / name, "--tureen-update-check"])
        check("trial " + version + " passes preflight", rc == 78)
        trial.symlink_to(slot)
        if slot == ".tureen-slot-a":
            rc, _, _ = run([base / name, "--version"])
            check("version query leaves trial pending", rc == 0 and trial.is_symlink() and not current.is_symlink())
            check_launch("first completed page activates slot A", False)
        else:
            check_launch("preflight-valid failed page rolls back and slot A starts", True)
            (candidate / (name + ".tpak")).write_bytes(b"incomplete")
            trial.symlink_to(slot)
            check_launch("unreadable trial rolls back and slot A starts", True)


def finish(summary, httpd):
    httpd.shutdown()
    ok = all(r["ok"] for r in RESULTS)
    out = {"ok": ok, "summary": summary, "results": RESULTS}
    with open(os.path.join(ARGS.res, "dist.json"), "w") as f:
        json.dump(out, f, indent=2)
        f.write("\n")
    print(f"dist: {sum(r['ok'] for r in RESULTS)}/{len(RESULTS)} checks passed")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
