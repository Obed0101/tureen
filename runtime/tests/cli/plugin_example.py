#!/usr/bin/env python3
"""End-to-end test of the native-extension example: build bindings, load a
real C++ sidecar through the dev runtime, and invoke it from TypeScript code
through the generated bindings in WebKitGTK.

Usage: plugin_example.py <tureen> <tureen-dev-runtime> <example-sidecar> <example-dir>
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE = map(pathlib.Path, sys.argv[1:5])
CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE = (p.resolve() for p in (CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE))
ROOT = EXAMPLE.parents[2]
failures = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        if detail:
            print("     " + str(detail)[:900])


def run(cmd, env=None, timeout=30, cwd=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout, cwd=cwd)


def last_json(text):
    for line in reversed([x for x in text.splitlines() if x.strip()]):
        try:
            return json.loads(line)
        except Exception:
            continue
    return {}


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    os.chmod(root, 0o700)
    app = root / "app"
    shutil.copytree(EXAMPLE, app, ignore=shutil.ignore_patterns("tureen.lock", "prebuilt", "__pycache__"))
    pkg = app / "plugins/hello"
    (pkg / "prebuilt/linux-x64").mkdir(parents=True)
    shutil.copy2(EXAMPLE_SIDECAR, pkg / "prebuilt/linux-x64/hello-sidecar")
    os.chmod(pkg / "prebuilt/linux-x64/hello-sidecar", 0o755)

    code = run([CLI, "plugin", "lock", "--project", app, "--json"])
    data = last_json(code.stdout)
    check("example package locks against tureen.lock v2",
          code.returncode == 0 and data.get("lockfileVersion") == 2, code.stdout + code.stderr)
    code = run([CLI, "plugin", "verify", "--project", app, "--json"])
    check("example package verifies", code.returncode == 0 and last_json(code.stdout).get("verified") == 1,
          code.stdout + code.stderr)

    # Regenerated bindings and docs match the committed files.
    gen = root / "gen"
    code = run([CLI, "plugin", "generate", "hello", "--out", gen, "--project", app, "--json"])
    check("example generated bindings match committed files",
          code.returncode == 0 and (gen / "js/index.ts").read_text() == (pkg / "js/index.ts").read_text() and
          (gen / "hello.md").read_text() == (pkg / "hello.md").read_text(), code.stdout + code.stderr)

    # Typecheck the page and generated bindings against the SDK when tsc exists.
    tsc = shutil.which("tsc")
    if tsc:
        tc = root / "typecheck"
        tc.mkdir()
        shutil.copy2(ROOT / "sdk/api/src/core.ts", tc / "core.ts")
        (tc / "main.ts").write_text((app / "web/main.ts").read_text().replace(
            'from "../plugins/hello/js/index.js"', 'from "./hello.js"'))
        (tc / "hello.ts").write_text((pkg / "js/index.ts").read_text().replace(
            'from "@tureen/api"', 'from "./core.js"'))
        p = run([tsc, "--noEmit", "--target", "ES2020", "--module", "ES2020", "--moduleResolution", "bundler",
                 "--lib", "ES2020,DOM", "--strict", tc / "core.ts", tc / "hello.ts", tc / "main.ts"],
                cwd=tc, timeout=60)
        check("example TypeScript page and generated bindings typecheck", p.returncode == 0, p.stdout + p.stderr)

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
    check("tureen dev starts the plugin example", p.returncode == 0 and bool(sid), p.stdout + p.stderr)
    try:
        if sid:
            expression = ("JSON.stringify({state: document.body ? (document.body.dataset.pluginSelftest||'') : '',"
                          " text: document.getElementById('out') ? document.getElementById('out').textContent : '',"
                          " detail: document.getElementById('detail') ? document.getElementById('detail').textContent : ''})")
            state, detail, output = "", "", ""
            deadline = time.monotonic() + 40
            while time.monotonic() < deadline:
                r = run([CLI, "eval", expression, "--project", app, "--json"], env=env, timeout=15)
                if r.returncode == 0:
                    outer = last_json(r.stdout)
                    inner = outer.get("result")
                    if isinstance(inner, str):
                        try:
                            info = json.loads(inner)
                            state = info.get("state", "")
                            output = info.get("text", "")
                            detail = info.get("detail", "")
                            if state in ("ok", "error"):
                                break
                        except Exception:
                            pass
                time.sleep(0.2)
            check("generated TypeScript bindings invoke the C++ sidecar in WebKitGTK",
                  state == "ok" and output == "Sidecar self-test passed.", (state, output, detail))
            parsed_detail = {}
            try:
                parsed_detail = json.loads(detail)
            except Exception:
                pass
            check("sidecar stream, events, whole bytes and M2 upload round-trip through the page",
                  parsed_detail.get("greeting") == "Hello, Ada!" and parsed_detail.get("progress") == [1, 2, 3, 4, 5, 6]
                  and parsed_detail.get("bytes") == 11
                  and parsed_detail.get("uploadBytes") == 2 * 1024 * 1024 + 12345
                  and parsed_detail.get("partialClosedEarly") is True, detail)

            # Planner/inspector visibility: lifecycle logs and plugin traces.
            r = run([CLI, "inspect", "plugins", "--project", app, "--json"], env=env, timeout=20)
            entries = last_json(r.stdout).get("entries", [])
            logs = [e for e in entries if e.get("kind") == "plugin" and e.get("event") == "log"]
            calls = [e for e in entries if e.get("event") == "call"]
            check("dev inspector plugins panel records lifecycle logs and calls",
                  r.returncode == 0 and any("plugin hello" in e.get("message", "") and "ready" in e.get("message", "")
                                            for e in logs) and
                  {"hello.greet", "hello.repeat", "hello.reverse", "hello.upload"} <= {e.get("operation") for e in calls},
                  r.stdout[:600] + r.stderr[:300])

            r = run([CLI, "inspect", "ipc", "--project", app, "--json"], env=env, timeout=20)
            ipc = last_json(r.stdout).get("entries", [])
            plugin_ipc = [e for e in ipc if e.get("plugin") == "hello" and e.get("kind") == "ipc"]
            operations = {e.get("operation") for e in plugin_ipc}
            summaries = [e for e in plugin_ipc if e.get("event") == "stream-summary"]
            check("dev inspector IPC panel records plugin origin, generation and stream counts",
                  r.returncode == 0 and {"hello.greet", "hello.repeat", "hello.reverse", "hello.upload"} <= operations and
                  all(e.get("pluginOrigin") == "plugin:hello" and isinstance(e.get("sidecarGeneration"), int) and
                      e["sidecarGeneration"] >= 1 for e in plugin_ipc) and
                  any(e.get("operation") == "hello.repeat" and e.get("streamBytes", 0) >= 18 and
                      e.get("streamCredits", 0) > 0 for e in summaries) and
                  any(e.get("operation") == "hello.reverse" and e.get("streamBytes") == 11 for e in summaries) and
                  any(e.get("operation") == "hello.upload" and
                      e.get("inputBytes", 0) >= 2 * 1024 * 1024 + 12345 and
                      e.get("inputCredits", 0) > 0 for e in summaries),
                  json.dumps(plugin_ipc)[:1200] + r.stderr[:300])

            r = run([CLI, "logs", "--level", "info", "--json", "--project", app], env=env, timeout=20)
            log_text = r.stdout
            check("tureen logs includes sidecar lifecycle lines",
                  r.returncode == 0 and "plugin hello" in log_text and "sidecar ready" in log_text,
                  r.stdout[:600] + r.stderr[:300])
    finally:
        if sid:
            stop = run([CLI, "session", "stop", sid, "--json"], env=env, timeout=20)
            if stop.returncode != 0:
                print("session stop:", stop.stdout, stop.stderr)

print("plugin example: " + ("ok" if not failures else "FAILED: " + ", ".join(failures)))
sys.exit(1 if failures else 0)
