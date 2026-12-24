"""Human and machine output of `tureen`: help, suggestions, errors, colors,
doctor and the live status view of `tureen dev`
(specs/product/DEVELOPER_EXPERIENCE.md#human-output).

Usage: ui.py <path to tureen> <repository root>
"""
import json
import os
import pty
import re
import select
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

T = sys.argv[1]
ROOT = Path(sys.argv[2])
ESC = "\x1b["
WORK = Path(tempfile.mkdtemp(prefix="tureen-ui-"))
os.chmod(WORK, 0o700)
BASE = {k: v for k, v in os.environ.items() if k not in {"NO_COLOR", "TERM", "COLUMNS"}}
BASE.update({"XDG_RUNTIME_DIR": str(WORK), "TUREEN_HOME": str(WORK / "home")})
failures = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        if detail:
            print("     " + str(detail)[:600])


def run(*args, env=None):
    e = dict(BASE)
    e.update(env or {})
    p = subprocess.run([T, *args], capture_output=True, text=True, env=e, timeout=60, stdin=subprocess.DEVNULL)
    return p.returncode, p.stdout, p.stderr


def last_json(out):
    lines = [x for x in out.splitlines() if x.strip()]
    return json.loads(lines[-1]) if lines else {}


# ---- help --------------------------------------------------------------
code, out, err = run("--help")
check("--help exits 0 with groups, examples and exit codes",
      code == 0 and "Dev loop:" in out and "Examples:" in out and "Exit codes:" in out, out[:300])
check("--help has no escape sequences when piped", ESC not in out)
code, out, _ = run("--help", "--color", "always")
check("--color always colors the help", code == 0 and ESC in out)
code, out, _ = run("--color=never", "--help", env={"TERM": "xterm"})
check("--color=never is accepted anywhere", code == 0 and ESC not in out)
code, out, err = run("--help", "--color", "purple", "--json")
check("--color with a bad value is a usage error", code == 2 and last_json(out)["error"]["code"] == "E_USAGE", out)
code, out, _ = run("help", "doctor")
check("help <command> prints usage and examples",
      code == 0 and "Usage: tureen doctor" in out and "tureen doctor --json" in out, out)
code, out, _ = run("doctor", "--help")
check("<command> --help prints examples", code == 0 and "Examples:" in out and "tureen doctor --json" in out, out)
code, out, _ = run("help", "--json")
cat = last_json(out)
names = [c["name"] for c in cat.get("commands", [])]
check("help --json lists commands", code == 0 and cat.get("ok") and {"dev", "doctor", "snapshot", "build"} <= set(names),
      out[:300])
check("help --json lists aliases",
      any(c["name"] == "cache" and c["aliases"] == ["store"] for c in cat["commands"]))
check("help preserves both the first and final example",
      any(c["name"] == "doctor" and c["examples"] == ["tureen doctor", "tureen doctor --json"]
          for c in cat["commands"]))
exits = {e["code"]: e["name"] for e in cat.get("exitCodes", [])}
check("help --json exit codes match the spec",
      exits == {0: "ok", 1: "failure", 2: "usage", 3: "config", 4: "environment", 5: "network", 6: "verification",
                7: "permission", 8: "confirmation", 9: "unavailable", 10: "tests", 130: "interrupted"}, exits)
spec = (ROOT / "specs/product/DEVELOPER_EXPERIENCE.md").read_text()
table = dict(re.findall(r"^\| (\d+) \| ([^|]+) \|$", spec, re.M))
check("every documented exit code is in the catalog", set(map(int, table)) == set(exits), sorted(table))
check("help --json is deterministic", run("help", "--json")[1] == out)

# ---- suggestions and machine-readable errors --------------------------
code, out, err = run("doctr")
check("unknown command suggests the closest one", code == 2 and "did you mean `tureen doctor`?" in err, err)
code, out, err = run("doctr", "--json")
e = last_json(out).get("error", {})
check("unknown command --json: code, hint, docs and exit",
      code == 2 and e.get("code") == "E_USAGE" and "tureen doctor" in e.get("hint", "") and
      e.get("docs", "").endswith("/docs/guides/errors.md#e_usage") and e.get("exit") == 2 and
      e.get("fix") == [e.get("hint")], out)
check("errors --json keep stdout to one JSON line and stderr empty", len(out.splitlines()) == 1 and err == "", err)
code, out, err = run("info", "--jsn")
check("unknown option suggests the closest one",
      code == 2 and "unknown option --jsn (did you mean --json?)" in err and "tureen info --help" in err, err)
check("human errors link to the error index", "docs:" in err and "errors.md#e_usage" in err, err)
code, out, err = run("snapshot", "--project", str(WORK / "missing"), "--json")
e = last_json(out).get("error", {})
check("errors without a fix of their own still have docs", code == 3 and e.get("code") == "E_NO_PROJECT" and
      e.get("docs", "").endswith("#e_no_project"), out)

# ---- error index -------------------------------------------------------
index = (ROOT / "docs/guides/errors.md").read_text()
documented = set(re.findall(r"^### (E_[A-Z0-9_]+)$", index, re.M))
used = set()
for d in ("cli/src", "runtime/src"):
    for p in (ROOT / d).rglob("*"):
        if p.suffix in {".cpp", ".h", ".js"} and "generated" not in p.parts:
            used |= set(re.findall(r'"(E_[A-Z0-9_]+)"', p.read_text(errors="replace")))
check("every error code is documented in docs/guides/errors.md", used <= documented, sorted(used - documented))

# ---- doctor ------------------------------------------------------------
fake = WORK / "fake-runtime"
fake.write_text("""#!/usr/bin/env python3
import json, os, socket, sys, time
if sys.argv[1:] == ["--probe"]:
    print(json.dumps({"runtime": "9.9.9", "webview": "FakeView 1.0"}))
    sys.exit(0)
s = socket.socket(socket.AF_UNIX)
s.connect(os.environ["TUREEN_DEV_SOCKET"])
def send(v):
    s.sendall(json.dumps(v).encode() + b"\\n")
send({"type": "hello", "token": os.environ["TUREEN_DEV_TOKEN"], "url": "tureen://app", "version": "9.9.9"})
send({"type": "page", "window": "main", "msg": {"k": "ready", "url": "tureen://app/"}})
send({"type": "page", "window": "main", "msg": {"k": "log", "level": "error", "text": "boom from the page"}})
buf = b""
while True:
    data = s.recv(65536)
    if not data:
        break
    buf += data
    while b"\\n" in buf:
        line, buf = buf.split(b"\\n", 1)
        req = json.loads(line)
        op = req.get("op")
        if "id" in req:
            send({"id": req["id"], "ok": True, "value": {}})
        if op == "quit":
            sys.exit(0)
        if op == "reload":
            time.sleep(0.05)
            send({"type": "page", "window": "main", "msg": {"k": "ready", "url": "tureen://app/"}})
""")
fake.chmod(0o700)
app = WORK / "app"
code, out, err = run("create", str(app), "--json")
check("create a project for doctor and dev", code == 0, out + err)
denv = {"TUREEN_DEV_RUNTIME": str(fake), "DISPLAY": ":99", "WAYLAND_DISPLAY": ""}
code, out, err = run("doctor", "--project", str(app), "--json", env=denv)
doc = last_json(out)
ids = [c["id"] for c in doc.get("checks", [])]
s = doc.get("summary", {})
check("doctor --json has a summary that matches the checks",
      doc.get("ok") and sum(s.values()) == len(ids) and s.get("error", 0) == 0 and doc.get("healthy"), out)
check("doctor reports runtime and WebView", {"project", "runtime", "webview", "sessions"} <= set(ids)
      and any(c["id"] == "webview" and c["message"] == "FakeView 1.0" for c in doc["checks"]), ids)
dist = run("cache", "status", "--json")[0] == 0
check("doctor reports the store in distribution builds", ("store" in ids) == dist, (dist, ids))
check("doctor exits 0 without errors", code == 0, code)
code, out, err = run("doctor", "--project", str(app), env=denv)
check("doctor prints an ASCII table", code == 0 and "| STATUS | CHECK" in out and re.search(r"^\+-+\+", out, re.M)
      and "0 errors" in out, out)
check("doctor has no escape sequences when piped", ESC not in out)
code, out, err = run("doctor", "--project", str(app), "--color", "always", env=denv)
check("doctor --color always colors the status", ESC + "32mok" in out, out[:200])
broken = WORK / "broken-runtime"
broken.write_text("#!/bin/sh\nexit 1\n")
broken.chmod(0o700)
code, out, err = run("doctor", "--project", str(app), env={**denv, "TUREEN_DEV_RUNTIME": str(broken)})
check("doctor errors carry a fix and the exit code", code == 4 and "| ERROR " in out and
      re.search(r"^\|\s+\|\s+\|\s+fix: ", out, re.M) and "(exit 4)" in out, out)


# ---- dev status view under a pseudo-terminal ---------------------------
def dev_pty(extra_env, until, timeout=30):
    env = dict(BASE)
    env.update(denv)
    env.update(extra_env)
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(T, [T, "dev", "--project", str(app)], env)
    out = b""
    deadline = time.time() + timeout
    edited = False
    while time.time() < deadline:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                break
            if not chunk:
                break
            out += chunk
        text = out.decode(errors="replace")
        if not edited and "ready (" in text:
            # A level 2 update: the fake runtime answers the reload with a page load.
            time.sleep(0.3)
            page = app / "web" / "index.html"
            page.write_text(page.read_text() + "\n<!-- edit -->\n")
            edited = True
        if until(text):
            break
    os.kill(pid, signal.SIGINT)
    end = time.time() + 15
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if not r:
            if os.waitpid(pid, os.WNOHANG)[0]:
                break
            continue
        try:
            chunk = os.read(fd, 65536)
        except OSError:
            break
        if not chunk:
            break
        out += chunk
    try:
        _, status = os.waitpid(pid, 0)
    except ChildProcessError:
        status = 0
    os.close(fd)
    return out.decode(errors="replace"), status


text, status = dev_pty({"TERM": "xterm"}, lambda t: "reloads   1 ok" in t and "1 errors" in t)
check("dev shows the status block on a terminal", "-- tureen dev s_" in text and "runtime   9.9.9" in text, text[-800:])
check("dev status counts reloads and console errors", "reloads   1 ok" in text and "1 errors" in text, text[-800:])
check("dev status lists ready windows", "windows   main" in text, text[-800:])
check("dev prints log lines above the block", "boom from the page" in text, text[-800:])
check("dev redraws with cursor movement", ESC + "10A" in text, text[-300:])
tail = text.rsplit("tureen dev: interrupted", 1)
check("dev erases the block on exit", len(tail) == 2 and "-- tureen dev" not in tail[1], repr(text[-300:]))
text, status = dev_pty({"TERM": "dumb"}, lambda t: "update level 2" in t)
check("TERM=dumb: plain log lines, no escape sequences", "ready (" in text and ESC not in text and
      "-- tureen dev" not in text, repr(text[-500:]))
text, status = dev_pty({"TERM": "xterm", "NO_COLOR": "1"}, lambda t: "reloads   1 ok" in t)
check("NO_COLOR keeps the block but drops colors", "-- tureen dev" in text and ESC + "1;31m" not in text and
      ESC + "1m" not in text, repr(text[-500:]))

if failures:
    print(f"{len(failures)} failed: {', '.join(failures)}")
    sys.exit(1)
print("ui: ok")
