#!/usr/bin/env python3
"""End-to-end update test on the host platform (Linux, Windows or macOS).

Lays out a signed runtime origin with tureen-release, imports it, builds an
app at 1.0.0, 2.0.0 and a broken 3.0.0 with `tureen build`, publishes the
updates with `tureen publish` to a loopback HTTP server, and runs the
packaged app in self-test mode:

  1. 1.0.0 finds 2.0.0, installs it and reports.
  2. The next start runs 2.0.0 as a trial; its first page loads, so it is
     kept.
  3. 2.0.0 installs 3.0.0, whose first page does not load: the next start
     rolls back and 2.0.0 runs again. (The updater does not remember a
     version that failed, so this 2.0.0 installs 3.0.0 once more.)

Also checks that `tureen publish` refuses a key the app does not trust and
that the updater refuses a manifest changed after signing.

Usage: update_e2e.py --tureen T --release R --runtime RT --key K --notices N
                     --work W [--profile full] [--minisign M]
The key directory holds pub and sec from `minisign -G -W`; the CLI must be
built with -DTUREEN_TRUSTED_KEYS set to that public key. RT must be built
with OpenSSL and a standard or full profile.
"""
import argparse
import functools
import http.server
import json
import os
import shutil
import stat
import subprocess
import sys
import tarfile
import threading
import zipfile

WINDOWS = sys.platform == "win32"
MACOS = sys.platform == "darwin"
FAILED = []
APP_ID = "dev.tureen.e2e.update"


def check(name, ok, detail=""):
    if not ok:
        FAILED.append(name)
    print(f"  {'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail else ""), flush=True)
    return ok


def run(cmd, env=None, timeout=300):
    e = dict(os.environ)
    e.update(env or {})
    p = subprocess.run([str(c) for c in cmd], env=e, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                       timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def tureen(*args, timeout=300):
    code, out, err = run([ARGS.tureen, *args, "--json"], env=ENV, timeout=timeout)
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


PAGE = """
addEventListener("load", async () => {
  const t = window.__tureen;
  const info = await t.invoke("app.getInfo");
  const out = { ok: true, version: info.version, installed: null };
  try {
    const u = await t.invoke("updater.check");
    if (u.available) {
      if (!u.manifestId || u.currentVersion !== info.version) throw new Error("invalid update identity");
      out.installed = (await t.invoke("updater.installChecked", {manifestId: u.manifestId})).version;
    }
  } catch (e) {
    out.error = (e && e.code) || String(e);
    out.message = (e && e.message) || "";
  }
  await t.invoke("test.report", out);
});
"""


def make_project(proj, version, port, pub, broken=False):
    web = os.path.join(proj, "web")
    os.makedirs(os.path.join(web, "__tureen"), exist_ok=True)
    with open(os.path.join(web, "index.html"), "w") as f:
        f.write('<!DOCTYPE html><title>Update E2E</title><script src="/app.js"></script>\n')
    with open(os.path.join(web, "app.js"), "w") as f:
        f.write(PAGE)
    # The reserved route answers 404, so this first page never loads.
    with open(os.path.join(web, "__tureen", "missing.html"), "w") as f:
        f.write('<!DOCTYPE html><script src="/app.js"></script>\n')
    manifest = {
        "app": {"id": APP_ID, "name": "Update E2E", "version": version},
        "frontend": {"root": "web"},
        "windows": [{"label": "main", "url": "/__tureen/missing.html" if broken else "/index.html"}],
        "capabilities": [{"id": "main", "windows": ["main"],
                          "permissions": ["app:read", "updater:check", "updater:install"]}],
        "modules": {"updater": {"endpoint": f"http://127.0.0.1:{port}/updates/{{target}}.json",
                                "pubkeys": [pub]}},
    }
    with open(os.path.join(proj, "tureen.json"), "w") as f:
        json.dump(manifest, f, indent=2)


def build(version, port, pub, broken=False):
    proj = os.path.join(ARGS.work, "app-" + version)
    fresh(proj)
    make_project(proj, version, port, pub, broken)
    code, doc, err = tureen("build", "--project", proj, "--offline", "--profile", ARGS.profile,
                            "--out", os.path.join(ARGS.work, "release"))
    check("tureen build " + version, code == 0, f"exit {code} {json.dumps(doc)[:300]} {err.strip()[-300:]}")
    return doc.get("artifact", "")


def extract(artifact, dest):
    """Returns the packaged executable."""
    fresh(dest)
    if artifact.endswith(".tar.gz"):
        with tarfile.open(artifact) as t:
            names = t.getnames()
            t.extractall(dest, filter="data")
        slug = names[0].split("/")[0]
        return os.path.join(dest, slug, slug)
    with zipfile.ZipFile(artifact) as z:
        names = z.namelist()
        z.extractall(dest)
    top = names[0].split("/")[0]
    if MACOS:
        exe = next(os.path.join(dest, n) for n in names
                   if n.startswith(top + "/Contents/MacOS/") and not n.endswith("/"))
    else:
        exe = os.path.join(dest, top, top + ".exe")
    # zipfile does not restore modes.
    os.chmod(exe, os.stat(exe).st_mode | stat.S_IXUSR)
    return exe


def launch(exe, label):
    code, out, err = run([exe], env={"TUREEN_SELFTEST": "1", "TUREEN_WATCHDOG_MS": "60000"}, timeout=180)
    reports = [json.loads(s[9:]) for s in out.splitlines() if s.startswith("SELFTEST ")]
    print(f"    {label}: exit {code}, reports {reports}" + (f", stderr {err.strip()[-300:]}" if err.strip() else ""),
          flush=True)
    return code, reports, err


def pointer(app_dir, name):
    p = os.path.join(app_dir, name)
    if os.path.islink(p):
        return os.readlink(p)
    if os.path.isfile(p):
        with open(p) as f:
            return f.read().strip()
    return None


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def publish(artifact, site, key=None):
    args = ["publish", artifact, "--out", site, "--notes", "e2e"]
    args += ["--key", key or os.path.join(ARGS.key, "sec"), "--minisign", ARGS.minisign]
    return tureen(*args)


def main():
    global ARGS, ENV
    ap = argparse.ArgumentParser()
    for a in ("--tureen", "--release", "--runtime", "--key", "--notices", "--work"):
        ap.add_argument(a, required=True)
    ap.add_argument("--profile", default="full")
    ap.add_argument("--minisign", default="minisign")
    ARGS = ap.parse_args()
    ARGS.work = os.path.abspath(ARGS.work)
    fresh(ARGS.work)
    ENV = {"TUREEN_HOME": os.path.join(ARGS.work, "home")}
    # A copy away from the build tree, so a dev runtime next to it does not
    # hide the store lookup.
    cli_dir = fresh(os.path.join(ARGS.work, "cli"))
    exe_name = "tureen.exe" if WINDOWS else "tureen"
    shutil.copy2(ARGS.tureen, os.path.join(cli_dir, exe_name))
    ARGS.tureen = os.path.join(cli_dir, exe_name)
    with open(os.path.join(ARGS.key, "pub")) as f:
        pub = f.read().splitlines()[1].strip()

    print("== signed runtime origin", flush=True)
    _, out, _ = run([ARGS.tureen, "version", "--json"])
    version = json.loads(out.strip())["version"]
    target = ("windows-x64" if WINDOWS else "macos-arm64" if MACOS else "linux-x64")
    origin = fresh(os.path.join(ARGS.work, "origin"))
    stage = fresh(os.path.join(ARGS.work, "bins"))
    rt = "tureen-runtime.exe" if WINDOWS else "tureen-runtime"
    shutil.copy2(ARGS.runtime, os.path.join(stage, rt))
    shutil.copy2(ARGS.notices, os.path.join(stage, "THIRD_PARTY_NOTICES.txt"))
    code, out, err = run([ARGS.release, "runtime", "--version", version, "--target", target, "--profile",
                          ARGS.profile, "--flavor", "release", "--out", origin, os.path.join(stage, rt),
                          os.path.join(stage, "THIRD_PARTY_NOTICES.txt")])
    if not check("tureen-release lays out the origin", code == 0, f"exit {code} {err.strip()[-300:]}"):
        return 1
    code, _, err = run([ARGS.minisign, "-S", "-s", os.path.join(ARGS.key, "sec"), "-m", out.strip().splitlines()[-1],
                        "-t", "tureen update e2e"])
    if not check("minisign signs the runtime manifest", code == 0, err.strip()[-300:]):
        return 1
    code, doc, err = tureen("cache", "import", origin)
    if not check("cache import", code == 0, f"exit {code} {json.dumps(doc)[:300]} {err.strip()[-300:]}"):
        for d, _, files in os.walk(origin):
            print(f"    {os.path.relpath(d, origin)}: {sorted(files)}", flush=True)
        return 1

    root = fresh(os.path.join(ARGS.work, "www"))
    site = os.path.join(root, "updates")
    httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=root))
    port = httpd.server_address[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    try:
        print("== build and publish", flush=True)
        a1, a2, a3 = build("1.0.0", port, pub), build("2.0.0", port, pub), build("3.0.0", port, pub, broken=True)
        if not (a1 and a2 and a3):
            return 1
        other = fresh(os.path.join(ARGS.work, "other-key"))
        run([ARGS.minisign, "-G", "-W", "-p", os.path.join(other, "pub"), "-s", os.path.join(other, "sec")])
        code, doc, _ = publish(a2, site, key=os.path.join(other, "sec"))
        check("publish refuses a key the app does not trust",
              code == 6 and (doc.get("error") or {}).get("code") == "E_VERIFICATION", f"exit {code} {doc}")
        code, doc, err = publish(a2, site)
        names = [f.get("path") for f in doc.get("files", [])]
        check("publish 2.0.0", code == 0 and doc.get("signed") is True and doc.get("target") == target
              and os.path.isfile(doc.get("signature", "")) and any(n.endswith(".tpak") for n in names),
              f"exit {code} {json.dumps(doc)[:400]} {err.strip()[-300:]}")
        if code != 0:
            return 1

        print("== install, trial, commit", flush=True)
        exe = extract(a1, os.path.join(ARGS.work, "installed"))
        app_dir = os.path.dirname(exe)
        code, reports, _ = launch(exe, "1.0.0")
        check("1.0.0 installs 2.0.0",
              code == 0 and reports == [{"ok": True, "version": "1.0.0", "installed": "2.0.0"}]
              and pointer(app_dir, ".tureen-trial") is not None, f"exit {code} {reports}")
        trial = pointer(app_dir, ".tureen-trial")
        code, reports, err = launch(exe, "trial 2.0.0")
        check("the trial of 2.0.0 loads its first page and is kept",
              code == 0 and reports == [{"ok": True, "version": "2.0.0", "installed": None}]
              and pointer(app_dir, ".tureen-trial") is None and pointer(app_dir, ".tureen-current") == trial
              and "health check failed" not in err, f"exit {code} {reports} current {pointer(app_dir, '.tureen-current')}")
        code, reports, _ = launch(exe, "2.0.0 again")
        check("2.0.0 starts from its slot", code == 0 and reports and reports[0].get("version") == "2.0.0",
              f"exit {code} {reports}")

        print("== tampered manifest", flush=True)
        code, doc, _ = publish(a3, site)
        check("publish 3.0.0", code == 0 and doc.get("signed") is True, f"exit {code} {json.dumps(doc)[:300]}")
        manifest = doc.get("manifest", "")
        # Bytes, not text: on Windows text mode would turn LF into CRLF.
        with open(manifest, "rb") as f:
            good = f.read()
        with open(manifest, "wb") as f:
            f.write(good.replace(b'"e2e"', b'"changed"'))
        code, reports, _ = launch(exe, "tampered")
        check("a changed manifest fails the signature check",
              code == 0 and reports and reports[0].get("error") == "E_SIGNATURE" and reports[0].get("installed") is None
              and pointer(app_dir, ".tureen-trial") is None, f"exit {code} {reports}")
        with open(manifest, "wb") as f:
            f.write(good)

        print("== rollback", flush=True)
        code, reports, _ = launch(exe, "2.0.0 installs 3.0.0")
        check("2.0.0 installs 3.0.0", code == 0 and reports
              and reports[0].get("installed") == "3.0.0" and pointer(app_dir, ".tureen-trial") is not None,
              f"exit {code} {reports}")
        code, reports, err = launch(exe, "trial 3.0.0")
        check("a trial whose first page fails rolls back to 2.0.0",
              code == 0 and reports and reports[0].get("version") == "2.0.0" and "health check failed" in err
              and pointer(app_dir, ".tureen-current") == trial,
              f"exit {code} {reports} current {pointer(app_dir, '.tureen-current')}")
    finally:
        httpd.shutdown()
    print(f"update e2e: {'FAIL ' + ', '.join(FAILED) if FAILED else 'ok'}", flush=True)
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
