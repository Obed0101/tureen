#!/usr/bin/env python3
"""Dev plugin relock/reload test: changing a locked plugin ops file while a
call is active makes the dev watcher rebuild the resolved registry, cancel
the old-generation call with E_CANCELLED, and start a new supervisor
generation on the next call.

Usage: plugin_dev_reload.py <tureen> <tureen-dev-runtime> <test-sidecar> <fixture-dir>
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

CLI, DEV_RUNTIME, SIDECAR, FIXTURE = map(pathlib.Path, sys.argv[1:5])
CLI, DEV_RUNTIME, SIDECAR, FIXTURE = (p.resolve() for p in (CLI, DEV_RUNTIME, SIDECAR, FIXTURE))
failures = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        if detail:
            print("     " + str(detail)[:900])


def run(cmd, env=None, timeout=30):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout)


def last_json(text):
    for line in reversed([x for x in text.splitlines() if x.strip()]):
        try:
            return json.loads(line)
        except Exception:
            pass
    return {}


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    os.chmod(root, 0o700)
    app = root / "app"
    pkg = app / "plugins/echo"
    (pkg / "ops").mkdir(parents=True)
    for target, name in [("linux-x64", "echo-sidecar"), ("macos-arm64", "echo-sidecar"),
                         ("windows-x64", "echo-sidecar.exe")]:
        d = pkg / "prebuilt" / target
        d.mkdir(parents=True)
        shutil.copy2(SIDECAR, d / name)
        os.chmod(d / name, 0o755)
    shutil.copy2(FIXTURE / "tureen-plugin.json", pkg / "tureen-plugin.json")
    shutil.copy2(FIXTURE / "ops/echo.json", pkg / "ops/echo.json")
    (app / "web").mkdir()
    (app / "web/index.html").write_text("<!doctype html><p>reload</p>")
    (app / "tureen.json").write_text(json.dumps({
        "app": {"id": "com.example.echo.reload", "name": "Echo reload", "version": "1.0.0"},
        "windows": [{"label": "main", "title": "Echo reload"}],
        "frontend": {"root": "web", "devServer": "none"},
        "capabilities": [{"id": "main", "windows": ["main"], "permissions": ["echo:call", "echo:stream"]}],
        "plugins": {"echo": {"path": "plugins/echo", "start": "lazy"}},
    }, indent=2))
    code = run([CLI, "plugin", "lock", "--project", app, "--json"])
    check("project locks before dev", code.returncode == 0, code.stdout + code.stderr)

    for name in ("home", "data", "config", "cache", "tmp", "run"):
        (root / name).mkdir()
    os.chmod(root / "run", 0o700)
    env = dict(os.environ)
    env.update({
        "HOME": str(root / "home"),
        "XDG_RUNTIME_DIR": str(root / "run"),
        "XDG_DATA_HOME": str(root / "data"),
        "XDG_CONFIG_HOME": str(root / "config"),
        "XDG_CACHE_HOME": str(root / "cache"),
        "TMPDIR": str(root / "tmp"),
        "TUREEN_HOME": str(root / "home/.tureen"),
        "TUREEN_DEV_RUNTIME": str(DEV_RUNTIME),
    })
    p = run([CLI, "dev", "--detach", "--no-vite", "--json", "--project", app], env=env, timeout=90)
    d = last_json(p.stdout)
    sid = d.get("session")
    check("dev session starts with plugin", p.returncode == 0 and bool(sid), p.stdout + p.stderr)
    try:
        if sid:
            def ev(expr):
                r = run([CLI, "eval", expr, "--project", app, "--json"], env=env, timeout=15)
                outer = last_json(r.stdout)
                return outer.get("result") if r.returncode == 0 else None

            # Wait for the page and start a hanging sidecar call.
            deadline = time.monotonic() + 30
            started = False
            while time.monotonic() < deadline:
                v = ev("(() => { window.__hangResult = null;"
                       " window.__tureen.invoke('echo.call', {action:'hang'})"
                       ".then(() => { window.__hangResult = {ok:true}; },"
                       " e => { window.__hangResult = {ok:false, code:e.code}; }); return true; })()")
                if v is True:
                    started = True
                    break
                time.sleep(0.2)
            check("page starts a hanging sidecar call", started)
            # Wait until the sidecar was started and the call is in flight.
            ready = False
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                r = run([CLI, "inspect", "plugins", "--project", app, "--json"], env=env, timeout=15)
                entries = last_json(r.stdout).get("entries", [])
                if any(e.get("event") == "call" and e.get("operation") == "echo.call" for e in entries):
                    ready = True
                    break
                time.sleep(0.2)
            check("sidecar call is in flight", ready)
            before = last_json(run([CLI, "inspect", "plugins", "--project", app, "--json"],
                                   env=env, timeout=15).stdout)
            starts_before = sum(1 for e in before.get("entries", [])
                                if e.get("event") == "log" and "started" in e.get("message", ""))

            # Change the plugin ops file, then relock. The watcher sees both
            # the package file and tureen.lock and must reload the registry.
            ops = pkg / "ops/echo.json"
            text = ops.read_text()
            ops.write_text(text.replace("Test sidecar operations", "Test sidecar operations reloaded",
                                       1))
            time.sleep(0.3)
            code = run([CLI, "plugin", "lock", "--project", app, "--json"])
            check("relock succeeds", code.returncode == 0, code.stdout + code.stderr)

            cancelled = False
            deadline = time.monotonic() + 20
            result = None
            while time.monotonic() < deadline:
                v = ev("JSON.stringify(window.__hangResult)")
                if isinstance(v, str):
                    try:
                        result = json.loads(v)
                    except Exception:
                        result = None
                    if result and result.get("code") == "E_CANCELLED":
                        cancelled = True
                        break
                time.sleep(0.2)
            check("active old-generation call is cancelled with E_CANCELLED",
                  cancelled and result and result.get("ok") is False and result.get("code") == "E_CANCELLED",
                  (result,))

            # A new call works and starts a new sidecar generation/process.
            ev("(() => { window.__after = null;"
               " window.__tureen.invoke('echo.call', {text:'after-reload'})"
               ".then(r => { window.__after = {ok:true, value:r}; },"
               " e => { window.__after = {ok:false, code:e.code}; }); return true; })()")
            after = None
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                v = ev("JSON.stringify(window.__after)")
                if isinstance(v, str):
                    try:
                        after = json.loads(v)
                    except Exception:
                        pass
                    if after:
                        break
                time.sleep(0.2)
            check("new-generation call succeeds after reload",
                  after and after.get("ok") is True and
                  after.get("value", {}).get("text") == "after-reload", after)

            plugs = last_json(run([CLI, "inspect", "plugins", "--project", app, "--json"],
                                  env=env, timeout=15).stdout)
            starts_after = sum(1 for e in plugs.get("entries", [])
                               if e.get("event") == "log" and "started" in e.get("message", ""))
            check("dev plugin reload starts a new sidecar generation",
                  starts_after > starts_before, (starts_before, starts_after))
    finally:
        if sid:
            stop = run([CLI, "session", "stop", sid, "--json"], env=env, timeout=20)
            if stop.returncode != 0:
                print("session stop:", stop.stdout, stop.stderr)

print("plugin dev reload: " + ("ok" if not failures else "FAILED: " + ", ".join(failures)))
sys.exit(1 if failures else 0)
