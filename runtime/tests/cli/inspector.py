"""Exercise one real dev session through the socket, MCP, HTTP and a second WebView."""
from http.client import HTTPConnection
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from urllib.parse import urlsplit

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("WebKit2", "4.1")
from gi.repository import GLib, Gtk, WebKit2

CLI = str(Path(sys.argv[1]).resolve())


def browser(url):
    # Drive the served page, not a copy of its rendering code. Nothing with
    # the URL fragment goes to stdout, the filesystem or a child command line.
    view = WebKit2.WebView()
    window = Gtk.Window()
    window.add(view)
    window.show_all()
    loop = GLib.MainLoop()
    state = {"stage": 0, "busy": False}
    def check():
        if state["busy"]:
            return True
        state["busy"] = True
        script = """(() => {
          if (!document.querySelector('#status')?.textContent.startsWith('Read from local device')) return '';
          if (location.hash || !document.querySelector('#output table')) return 'bad';
          if (document.querySelector('#title').textContent === 'Sessions & devices') {
            document.querySelector('[data-panel="permissions"]').click(); return 'clicked';
          }
          return document.querySelector('#output').textContent.includes('E_PERMISSION_DENIED') ? 'done' : '';
        })()"""
        def evaluated(v, result, *_):
            state["busy"] = False
            try:
                value = v.evaluate_javascript_finish(result).to_string()
            except GLib.Error:
                return
            if value == "clicked":
                state["stage"] = 1
            if value == "done" and state["stage"] == 1:
                state["stage"] = 2
                loop.quit()
        view.evaluate_javascript(script, -1, None, None, None, evaluated, None)
        return True
    view.load_uri(url)
    timer = GLib.timeout_add(100, check)
    GLib.timeout_add_seconds(15, lambda: (loop.quit(), False)[1])
    loop.run()
    GLib.source_remove(timer)
    window.destroy()
    assert state["stage"] == 2, "inspector did not render the permission decision"


def run(root):
    project = root / "app"
    def cli(*args, ok=True):
        p = subprocess.run([CLI, *args, "--json"], cwd=project if project.exists() else root,
                           capture_output=True, text=True, timeout=35)
        assert (p.returncode == 0) == ok, (args[0], p.returncode, p.stderr[:200])
        return json.loads(p.stdout)
    cli("create", str(project))
    js = project / "web/main.js"
    with js.open("a") as f:
        f.write("""
console.warn("inspector fixture");
console.warn("Authorization: redaction-fixture");
dispatchEvent(new ErrorEvent("error", {message:"mapped fixture", filename:new URL("fixture.js", location.href).href, lineno:1, colno:1}));
const secret = document.createElement("strong");
secret.dataset.tureenRedact = ""; secret.textContent = "hidden-fixture";
document.body.append(secret);
window.__tureen.invoke("window.setTitle",{title:"private-argument"}).catch(() => {});
window.__tureen.emit("inspect-ready", {value:"private-event"});
""")
    (project / "web/fixture.js.map").write_text(json.dumps(
        {"version":3,"sources":["src/fixture.ts"],"names":[],"mappings":"AAKA"}))
    ready = cli("dev", "--detach")
    try:
        deadline = time.monotonic() + 15
        while not cli("inspect", "events")["entries"]:
            assert time.monotonic() < deadline, "app did not emit"
            time.sleep(.1)
        def query(panel, *args):
            return cli("inspect", panel, *args)
        session = query("sessions")
        assert session["connected"] and session["session"] == ready["session"]
        assert session["windows"][0]["label"] == "main"
        trace = query("ipc")
        denied = next(x for x in trace["entries"] if x["operation"] == "window.setTitle")
        assert denied["decision"]["allowed"] is False and denied["result"] == "E_PERMISSION_DENIED"
        assert denied["durationUs"] >= 0 and "private-argument" not in json.dumps(trace)
        assert "private-event" not in json.dumps(query("events"))
        assert query("permissions")["capabilities"][0]["id"] == "main"
        logs = json.dumps(query("console", "--level", "warn"))
        assert "inspector fixture" in logs and "redaction-fixture" not in logs
        assert "fixture.ts:6:1" in logs
        elements = query("elements")
        assert "hidden-fixture" not in json.dumps(elements)
        button = next(n for n in elements["nodes"] if n["role"] == "button")
        assert button["box"][2] > 0 and button["ref"].startswith("d")
        assert query("storage")["storeError"] == "E_PERMISSION_DENIED"
        assert query("performance")["documentAgeMs"] >= 0
        cli("reload", "--level", "2")
        assert query("updates")["entries"][-1]["level"] == 2
        first = query("ipc", "--limit", "1")
        assert first["entries"][0]["seq"] < first["cursor"]
        assert all(x["seq"] >= first["cursor"] for x in query("ipc", "--since", str(first["cursor"]))["entries"])
        assert not query("ipc", "--window", "absent")["entries"]
        assert cli("inspect", "dev.eval", ok=False)["error"]["code"] == "E_UNSUPPORTED"
        assert cli("inspect", "ipc", "--limit", "0", ok=False)["error"]["code"] == "E_INVALID_ARGUMENT"
        print("PASS CLI: nine panels, permission denial, redaction, cursor, filters and invalid reads", flush=True)
        requests = [{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25"}},
                    {"jsonrpc":"2.0","id":2,"method":"tools/call",
                     "params":{"name":"tureen_inspector_query","arguments":{"panel":"sessions"}}}]
        p = subprocess.run([CLI, "mcp", "serve", "--stdio"], cwd=project, text=True, capture_output=True,
                           input="".join(json.dumps(r) + "\n" for r in requests), check=True, timeout=10)
        mcp = json.loads(p.stdout.splitlines()[-1])["result"]["structuredContent"]
        assert mcp["session"] == session["session"] and mcp["windows"] == session["windows"]
        print("PASS MCP: same session and windows", flush=True)
        url = cli("inspect")["url"]
        parts = urlsplit(url)
        assert parts.hostname == "127.0.0.1" and not parts.query and len(parts.fragment) == 64
        bearer = {"Authorization": "Bearer " + parts.fragment}
        def http(path, headers, method="GET"):
            c = HTTPConnection(parts.hostname, parts.port, timeout=8)
            try:
                c.request(method, path, headers=headers)
                r = c.getresponse()
                return r.status, r.read()
            finally:
                c.close()
        assert http("/api/sessions", {})[0] == 401
        assert http("/api/sessions?token=" + parts.fragment, {})[0] == 401
        assert http("/api/sessions", {**bearer, "Origin":"null"})[0] == 403
        assert http("/", {"Host":"untrusted.invalid"})[0] == 403
        assert http("/api/dev.eval", bearer)[0] == 400
        assert http("/api/sessions", bearer, "POST")[0] == 405
        assert json.loads(http("/api/sessions", bearer)[1])["windows"] == session["windows"]
        print("PASS HTTP: loopback, bearer, Host, Origin, method and read-only routing", flush=True)
        browser(url)
        print("PASS WebKitGTK: private URL, sessions table, navigation to recorded denial", flush=True)
    finally:
        cli("session", "stop")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        os.environ["XDG_RUNTIME_DIR"] = tmp
        os.environ["XDG_DATA_HOME"] = str(Path(tmp) / "data")
        run(Path(tmp))
