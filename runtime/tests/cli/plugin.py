#!/usr/bin/env python3
"""CLI plugin package tests: strict config, lockfile v2, verify, list,
generate, permissions/doctor integration and tamper refusal.

Usage: plugin.py <tureen> <sidecar-binary> <tests/sidecar dir>
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

T, SIDECAR, FIXTURE = sys.argv[1], pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3])
failures = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        if detail:
            print("     " + str(detail)[:600])


def run(args, project, code=None):
    env = dict(os.environ)
    p = subprocess.run([T, *args, "--project", str(project), "--json"], capture_output=True, text=True, env=env,
                       timeout=30)
    try:
        data = json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {}
    except Exception:
        data = {}
    if code is not None and p.returncode != code:
        check("exit code for " + " ".join(args), False, (p.returncode, p.stdout, p.stderr))
    return p.returncode, data, p.stdout, p.stderr


def make_project(root):
    app = root / "app"
    pkg = app / "plugins/echo"
    (pkg / "ops").mkdir(parents=True)
    for target, name in [("linux-x64", "echo-sidecar"), ("macos-arm64", "echo-sidecar"),
                         ("windows-x64", "echo-sidecar.exe")]:
        d = pkg / "prebuilt" / target
        d.mkdir(parents=True)
        shutil.copy2(SIDECAR, d / name)
    shutil.copy2(FIXTURE / "tureen-plugin.json", pkg / "tureen-plugin.json")
    shutil.copy2(FIXTURE / "ops/echo.json", pkg / "ops/echo.json")
    (app / "web").mkdir()
    (app / "web/index.html").write_text("<!doctype html><p>fixture</p>")
    (app / "tureen.json").write_text(json.dumps({
        "app": {"id": "com.example.echo", "name": "Echo", "version": "1.0.0"},
        "windows": [{"label": "main", "title": "Echo"}],
        "frontend": {"root": "web", "devServer": "none"},
        "capabilities": [{"id": "main", "windows": ["main"], "permissions": ["echo:call", "echo:stream"]}],
        "plugins": {"echo": {"path": "plugins/echo", "start": "lazy"}},
    }, indent=2))
    return app, pkg


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    app, pkg = make_project(root)
    env = dict(os.environ)

    code, d, out, err = run(["info"], app)
    check("info reports plugin names", code == 0 and d.get("project", {}).get("plugins") == ["echo"], out + err)

    code, d, _, _ = run(["plugin", "list"], app)
    check("plugin list shows unlocked package", code == 0 and d.get("plugins")[0]["locked"] is False and
          "echo.stream" in d["plugins"][0]["operations"], d)

    code, d, _, _ = run(["permissions", "list"], app)
    perms = {x["permission"]: x for x in d} if isinstance(d, list) else {}
    code2, d2, out2, _ = subprocess.run([T, "permissions", "list", "--config", str(app / "tureen.json"), "--json"],
                                        capture_output=True, text=True).returncode, None, None, None
    p = subprocess.run([T, "permissions", "list", "--config", str(app / "tureen.json"), "--json"],
                       capture_output=True, text=True)
    perms = {x["permission"]: x for x in json.loads(p.stdout)} if p.returncode == 0 else {}
    check("permissions list includes plugin permissions, operations and origin",
          "echo:call" in perms and perms["echo:call"].get("origin") == "plugin:echo" and
          perms["app:read"].get("origin") == "core" and
          "echo.stream" in perms["echo:stream"]["operations"] and
          "echo.path" in perms["echo:call"]["operations"], p.stdout + p.stderr)

    p = subprocess.run([T, "permissions", "explain", "echo.stream", "--config", str(app / "tureen.json"),
                        "--args", '{"chunks":2}', "--json"], capture_output=True, text=True)
    ed = json.loads(p.stdout) if p.stdout.strip() else {}
    check("permissions explain resolves a plugin operation and origin", p.returncode == 0 and
          ed.get("operationOrigin") == "plugin:echo" and
          ed.get("decision", {}).get("allowed") is True, p.stdout + p.stderr)

    p = subprocess.run([T, "schema", "ops", "--project", str(app), "--json"], capture_output=True, text=True)
    sc = json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {}
    plugin_sc = sc.get("echo.stream", {})
    check("schema ops includes plugin operation schemas and origins",
          p.returncode == 0 and "project.info" in sc and sc["project.info"].get("origin") == "core" and
          plugin_sc.get("origin") == "plugin:echo" and plugin_sc.get("permission") == "echo:stream" and
          "chunks" in plugin_sc.get("properties", {}), p.stdout[:500] + p.stderr[:300])

    # Missing target binary refuses lock with a config error.
    (pkg / "prebuilt/macos-arm64/echo-sidecar").unlink()
    code, d, _, _ = run(["plugin", "lock"], app)
    check("lock refuses a missing declared target", code == 3 and d.get("ok") is False, d)
    shutil.copy2(SIDECAR, pkg / "prebuilt/macos-arm64/echo-sidecar")

    # No/v1 lock cannot verify plugins.
    code, d, _, _ = run(["plugin", "verify"], app)
    check("verify refuses a missing v2 plugin entry", code == 6 and
          d.get("error", {}).get("code") == "E_LOCK_MISMATCH", d)
    (app / "tureen.lock").write_text('{"lockfileVersion":1,"runtimes":[]}\n')
    code, d, _, _ = run(["plugin", "verify"], app)
    check("verify refuses a v1 lock with declared plugins", code == 6 and
          d.get("error", {}).get("code") == "E_LOCK_MISMATCH", d)

    code, d, _, _ = run(["plugin", "lock"], app)
    check("plugin lock writes version 2", code == 0 and d.get("lockfileVersion") == 2, d)
    lock = json.loads((app / "tureen.lock").read_text())
    pin = lock["plugins"][0]
    check("lock pins manifest, ops and every target binary",
          lock["lockfileVersion"] == 2 and pin["name"] == "echo" and pin["abi"] == 1 and
          len(pin["manifest"]) == 64 and
          {(f["path"], f.get("target", "")) for f in pin["files"]} == {
              ("ops/echo.json", ""),
              ("prebuilt/linux-x64/echo-sidecar", "linux-x64"),
              ("prebuilt/macos-arm64/echo-sidecar", "macos-arm64"),
              ("prebuilt/windows-x64/echo-sidecar.exe", "windows-x64"),
          } and all(len(f["blake3"]) == 64 and f["size"] > 0 for f in pin["files"]), pin)

    code, d, _, _ = run(["plugin", "verify"], app)
    check("plugin verify accepts the locked package", code == 0 and d.get("verified") == 1, d)
    code, d, _, _ = run(["plugin", "list"], app)
    check("plugin list reports locked", code == 0 and d["plugins"][0]["locked"] is True, d)

    # Doctor includes the plugin check.
    p = subprocess.run([T, "doctor", "--project", str(app), "--json"], capture_output=True, text=True)
    doc = json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {}
    plugin_checks = [c for c in doc.get("checks", []) if c.get("id") == "plugins"]
    check("doctor validates plugin packages", plugin_checks and plugin_checks[0]["status"] == "ok", p.stdout)

    # Generate TS bindings and docs.
    code, d, _, _ = run(["plugin", "generate", "echo", "--api", "@tureen/api"], app)
    ts_path = pkg / "js/index.ts"
    ts = ts_path.read_text() if ts_path.exists() else ""
    check("plugin generate writes typed bindings and docs",
          code == 0 and ts_path.exists() and (pkg / "echo.md").exists() and
          "function stream" in ts and "ReadableStream<Uint8Array>" in ts and
          "stream((r as unknown as Record<string, number>).data)" in ts, d)
    rev_start = ts.find("export function reverse")
    rev = ts[rev_start:rev_start + 260] if rev_start >= 0 else ""
    check("generated body+bytes binding takes a data parameter",
          "data: ArrayBuffer | ArrayBufferView | Blob" in rev and "body: data" in rev, rev)
    bodylen_start = ts.find("export function bodylen")
    check("generated body binding takes a data parameter",
          "data: ArrayBuffer | ArrayBufferView | Blob" in ts[bodylen_start:bodylen_start + 240],
          ts[bodylen_start:bodylen_start + 240])

    # Tampering fails verify and doctor.
    with open(pkg / "prebuilt/linux-x64/echo-sidecar", "ab") as f:
        f.write(b"x")
    code, d, _, _ = run(["plugin", "verify"], app)
    check("tampered binary fails verify", code == 6 and d.get("error", {}).get("code") == "E_LOCK_MISMATCH", d)
    p = subprocess.run([T, "doctor", "--project", str(app), "--json"], capture_output=True, text=True)
    doc = json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {}
    plugin_checks = [c for c in doc.get("checks", []) if c.get("id") == "plugins"]
    check("doctor reports tampered plugin", plugin_checks and plugin_checks[0]["status"] == "error", p.stdout)
    shutil.copy2(SIDECAR, pkg / "prebuilt/linux-x64/echo-sidecar")

    # Tampered ops or manifest file also fails verify.
    ops_path = pkg / "ops/echo.json"
    ops_original = ops_path.read_text()
    ops_path.write_text(ops_original.replace("Echo text", "Changed text", 1))
    code, d, _, _ = run(["plugin", "verify"], app)
    check("tampered ops file fails verify", code == 6 and d.get("error", {}).get("code") == "E_LOCK_MISMATCH", d)
    ops_path.write_text(ops_original)
    man_path = pkg / "tureen-plugin.json"
    man_original = man_path.read_text()
    man_path.write_text(man_original.replace('"license": "MIT"', '"license": "Apache-2.0"'))
    code, d, _, _ = run(["plugin", "verify"], app)
    check("tampered manifest fails verify", code == 6 and d.get("error", {}).get("code") == "E_LOCK_MISMATCH", d)
    man_path.write_text(man_original)

    # minRuntime above this CLI is refused at lock time with a clear error.
    man_path.write_text(man_original.replace('"minRuntime": "0.6.0"', '"minRuntime": "99.0.0"'))
    code, d, _, _ = run(["plugin", "lock"], app)
    check("lock refuses a plugin requiring a newer runtime",
          code == 3 and d.get("error", {}).get("code") == "E_CONFIG" and
          "requires runtime 99.0.0" in d.get("error", {}).get("message", ""), d)
    man_path.write_text(man_original)

    # Generated docs include operations, events and streams; --out writes elsewhere.
    gen = root / "generated"
    code, d, _, _ = run(["plugin", "generate", "echo", "--out", str(gen), "--api", "./api.js"], app)
    gen_ts = gen / "js/index.ts"
    gen_md = gen / "echo.md"
    check("plugin generate --out writes both files",
          code == 0 and gen_ts.exists() and gen_md.exists() and
          'from "./api.js"' in gen_ts.read_text(), d)
    md = gen_md.read_text() if gen_md.exists() else ""
    check("generated docs list operations, streams and events",
          "`echo.stream`" in md and "Output streams: `data`" in md and "`echo.progress`" in md and "bytes" in md, md[:400])

    # Capability permissions are validated by lock/list/verify/build helpers.
    cfg_path = app / "tureen.json"
    cfg_original = cfg_path.read_text()
    cfg = json.loads(cfg_original)
    cfg["capabilities"][0]["permissions"].append("echo:missing")
    cfg_path.write_text(json.dumps(cfg))
    code, d, _, _ = run(["plugin", "lock"], app)
    check("lock rejects an unknown plugin capability permission",
          code == 3 and d.get("error", {}).get("code") == "E_CONFIG" and "echo:missing" in d.get("error", {}).get("message", ""), d)
    code, d, _, _ = run(["plugin", "list"], app)
    check("plugin list rejects an unknown plugin capability permission", code == 3, d)
    cfg_path.write_text(cfg_original)

    # Symlink containment for package, ops file and target binary.
    outside = root / "outside-pkg"
    (outside / "ops").mkdir(parents=True)
    (outside / "tureen-plugin.json").write_text(man_original)
    (outside / "ops/echo.json").write_text(ops_original)
    bad = root / "badlink"
    (bad / "web").mkdir(parents=True)
    (bad / "web/index.html").write_text("x")
    (bad / "plugins").mkdir()
    os.symlink(outside, bad / "plugins/echo")
    (bad / "tureen.json").write_text(cfg_original)
    code, d, _, _ = run(["plugin", "lock"], bad)
    check("lock refuses a plugin path symlink outside the project",
          code == 3 and "leaves the project" in d.get("error", {}).get("message", ""), d)

    bad2 = root / "badops"
    shutil.copytree(app, bad2, symlinks=True)
    (bad2 / "tureen.lock").unlink(missing_ok=True)
    (bad2 / "plugins/echo/ops/echo.json").unlink()
    outside_ops = root / "outside-ops.json"
    outside_ops.write_text(ops_original)
    os.symlink(outside_ops, bad2 / "plugins/echo/ops/echo.json")
    code, d, _, _ = run(["plugin", "lock"], bad2)
    check("lock refuses an ops symlink outside the package",
          code == 3 and "leaves the package" in d.get("error", {}).get("message", ""), d)

    badman = root / "badmanifest"
    shutil.copytree(app, badman, symlinks=True)
    (badman / "tureen.lock").unlink(missing_ok=True)
    (badman / "plugins/echo/tureen-plugin.json").unlink()
    outside_man = root / "outside-manifest.json"
    outside_man.write_text(man_original)
    os.symlink(outside_man, badman / "plugins/echo/tureen-plugin.json")
    code, d, _, _ = run(["plugin", "lock"], badman)
    check("lock refuses a manifest symlink outside the package",
          code == 3 and "leaves the package" in d.get("error", {}).get("message", ""), d)

    bad3 = root / "badbin"
    shutil.copytree(app, bad3, symlinks=True)
    (bad3 / "tureen.lock").unlink(missing_ok=True)
    target = bad3 / "plugins/echo/prebuilt/linux-x64/echo-sidecar"
    target.unlink()
    outside_bin = root / "outside-sidecar"
    shutil.copy2(SIDECAR, outside_bin)
    os.symlink(outside_bin, target)
    code, d, _, _ = run(["plugin", "lock"], bad3)
    check("lock refuses a target symlink outside the package",
          code == 3 and "leaves the package" in d.get("error", {}).get("message", ""), d)

    # M2 accepts JS-to-native input stream ports and generates streaming bindings.
    inapp = root / "withinput"
    shutil.copytree(app, inapp, symlinks=True)
    (inapp / "tureen.lock").unlink(missing_ok=True)
    code, d, _, _ = run(["plugin", "lock"], inapp)
    check("lock accepts M2 input stream ports", code == 0 and d.get("lockfileVersion") == 2, d)
    gen_in = root / "gen-input"
    code, d, _, _ = run(["plugin", "generate", "echo", "--out", str(gen_in)], inapp)
    gen_in_ts = (gen_in / "js/index.ts").read_text() if (gen_in / "js/index.ts").exists() else ""
    gen_in_md = (gen_in / "echo.md").read_text() if (gen_in / "echo.md").exists() else ""
    check("generated binding accepts stream input union and passes streams option",
          code == 0 and
          "data: ReadableStream<Uint8Array> | ArrayBuffer | ArrayBufferView | Blob" in gen_in_ts and
          'const _stream0 = params["data"];' in gen_in_ts and
          "streams: { data: _stream0 }" in gen_in_ts and
          "Input streams: `data`" in gen_in_md, gen_in_ts[gen_in_ts.find("export function upload"):][:500])
    # Non-identifier property names are quoted in generated TypeScript.
    weird = root / "weirdprop"
    shutil.copytree(inapp, weird, symlinks=True)
    (weird / "tureen.lock").unlink(missing_ok=True)
    ops_w = json.loads(ops_original)
    ops_w["ops"].append({
        "op": "echo.weird", "summary": "Weird input name.", "params": {
            "type": "object", "properties": {"data-file": {"type": "stream"}}, "required": ["data-file"]},
        "result": {"type": "object", "properties": {"content-type": {"type": "string"}},
                   "required": ["content-type"]},
        "permission": "echo:call", "platforms": ["linux"], "since": "0.6.0", "stability": "experimental"})
    (weird / "plugins/echo/ops/echo.json").write_text(json.dumps(ops_w, indent=2))
    gen_w = root / "gen-weird"
    code, d, _, _ = run(["plugin", "generate", "echo", "--out", str(gen_w)], weird)
    weird_ts = (gen_w / "js/index.ts").read_text() if (gen_w / "js/index.ts").exists() else ""
    check("generated TypeScript quotes non-identifier property names",
          code == 0 and '"data-file": ReadableStream<Uint8Array> | ArrayBuffer | ArrayBufferView | Blob' in weird_ts and
          'const _stream0 = params["data-file"];' in weird_ts and
          '"content-type": string;' in weird_ts,
          weird_ts[weird_ts.find("export function weird"):][:500])

    # Strict tureen.json plugins map errors.
    bad = app / "bad"
    bad.mkdir()
    (bad / "tureen.json").write_text('{"plugins":{"echo":{"path":"plugins/echo","extra":true}}}')
    p = subprocess.run([T, "info", "--project", str(bad), "--json"], capture_output=True, text=True)
    d = json.loads(p.stdout.splitlines()[-1]) if p.stdout.strip() else {}
    check("unknown plugin key is a configuration error",
          p.returncode == 3 and "plugins.echo.extra" in d.get("error", {}).get("message", ""), p.stdout)

    # Lockfile v1 runtime-only is upgraded on the next plugin lock write.
    (app / "tureen.lock").write_text('{"lockfileVersion":1,"runtimes":[]}\n')
    shutil.copy2(SIDECAR, pkg / "prebuilt/linux-x64/echo-sidecar")
    code, d, _, _ = run(["plugin", "lock"], app)
    check("plugin lock migrates v1 lock to v2", code == 0 and
          json.loads((app / "tureen.lock").read_text())["lockfileVersion"] == 2, d)

print("plugin CLI: " + ("ok" if not failures else "FAILED: " + ", ".join(failures)))
sys.exit(1 if failures else 0)
