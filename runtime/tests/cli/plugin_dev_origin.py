#!/usr/bin/env python3
"""Dev-origin byte-channel test: a page served from a loopback HTTP origin
(standing in for Vite) must route /__tureen/call, /__tureen/upload and
/__tureen/stream through the token-protected dev loopback server, not the
page origin.

Usage: plugin_dev_origin.py <tureen> <tureen-dev-runtime> <example-sidecar> <example-dir>
"""
import http.server
import json
import os
import pathlib
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE = map(pathlib.Path, sys.argv[1:5])
CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE = (p.resolve() for p in (CLI, DEV_RUNTIME, EXAMPLE_SIDECAR, EXAMPLE))
failures = []


def check(name, ok, detail=""):
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        if detail:
            print("     " + str(detail)[:1200])


def run(cmd, env=None, timeout=30):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env, timeout=timeout)


def last_json(text):
    for line in reversed([x for x in text.splitlines() if x.strip()]):
        try:
            return json.loads(line)
        except Exception:
            pass
    return {}


PAGE = r"""<!doctype html>
<meta charset="utf-8">
<title>Dev origin bridge</title>
<body>
<pre id="out">loading</pre>
<script>
const T = window.__tureen;
const enc = new TextEncoder();
const dec = new TextDecoder();
(async () => {
  const data = new Uint8Array(200000);
  for (let i = 0; i < data.length; i++) data[i] = (i * 29 + 7) & 255;
  let expected = 0;
  for (const b of data) expected = (Math.imul(expected, 31) + b) >>> 0;
  let off = 0, pulls = 0;
  const source = new ReadableStream({
    pull(c) {
      if (off >= data.length) { c.close(); return; }
      const n = Math.min(65536, data.length - off);
      const chunk = data.slice(off, off + n);
      off += n;
      pulls++;
      c.enqueue(chunk);
    }
  }, { highWaterMark: 0 });
  const up = await T.invoke("hello.upload", {}, { streams: { data: source }, timeoutMs: 20000 });
  if (up.bytes !== data.length || up.checksum !== expected)
    throw new Error("upload " + JSON.stringify(up) + " expected " + expected);
  const rep = await T.invoke("hello.repeat", { text: "xyz", chunks: 3 }, { timeoutMs: 10000 });
  const reader = T.stream(rep.data).getReader();
  let streamed = "";
  for (;;) {
    const r = await reader.read();
    if (r.done) break;
    streamed += dec.decode(r.value);
  }
  if (streamed !== "xyzxyzxyz") throw new Error("stream " + streamed);
  const rev = await T.invoke("hello.reverse", { tag: "dev" },
    { body: enc.encode("abcdef"), binary: true, timeoutMs: 10000 });
  if (dec.decode(rev) !== "fedcba") throw new Error("reverse " + dec.decode(rev));
  document.getElementById("out").textContent = JSON.stringify({
    uploadBytes: up.bytes, checksum: up.checksum, sourcePulls: pulls,
    stream: streamed, reverse: dec.decode(rev)
  });
  document.body.dataset.devOrigin = "ok";
})().catch((e) => {
  document.getElementById("out").textContent = "ERR " + (e && e.code) + " " + (e && e.message || e);
  document.body.dataset.devOrigin = "error";
});
</script>
"""

SECOND_PAGE = r"""<!doctype html>
<meta charset="utf-8">
<title>Second window</title>
<body>
<pre id="out">loading</pre>
<script>
const T = window.__tureen;
(async () => {
  const results = {};
  try {
    await T.invoke("hello.reverse", {}, { body: new Uint8Array([1]), binary: true, timeoutMs: 8000 });
    results.denied = "unexpected";
  } catch (e) {
    results.denied = e && e.code;
  }
  const base = window.__TUREEN_DEV_ASSET_ORIGIN + "/" + window.__TUREEN_DEV_ASSET_TOKEN + "/__tureen/";
  const url = base + "upload?call=999&port=data&seq=0&last=0";
  try {
    const r = await fetch(url, { method: "POST", body: new Uint8Array(0),
      headers: { "X-Tureen-Window-Token": "main" } });
    results.spoof = r.status;
  } catch (e) { results.spoof = "error"; }
  try {
    const r = await fetch(url, { method: "POST", body: new Uint8Array(0) });
    results.missing = r.status;
  } catch (e) { results.missing = "error"; }
  try {
    const r = await fetch(url, { method: "POST", body: new Uint8Array(0),
      headers: { "X-Tureen-Window-Token": window.__TUREEN_WINDOW_TOKEN } });
    results.own = r.status;
  } catch (e) { results.own = "error"; }
  document.getElementById("out").textContent = JSON.stringify(results);
  document.body.dataset.second = "done";
})().catch((e) => {
  document.getElementById("out").textContent = "ERR " + (e && e.message || e);
  document.body.dataset.second = "error";
});
</script>
"""

seen_paths = []


class PageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        seen_paths.append(self.path)
        route = self.path.split("?", 1)[0]
        if route == "/second.html":
            page = SECOND_PAGE
        elif route in ("/", "/index.html"):
            page = PAGE
        else:
            self.send_response(404)
            self.end_headers()
            return
        body = page.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with tempfile.TemporaryDirectory() as td:
    root = pathlib.Path(td)
    os.chmod(root, 0o700)
    app = root / "app"
    shutil.copytree(EXAMPLE, app, ignore=shutil.ignore_patterns("tureen.lock", "prebuilt", "__pycache__"))
    pkg = app / "plugins/hello"
    (pkg / "prebuilt/linux-x64").mkdir(parents=True)
    shutil.copy2(EXAMPLE_SIDECAR, pkg / "prebuilt/linux-x64/hello-sidecar")
    os.chmod(pkg / "prebuilt/linux-x64/hello-sidecar", 0o755)

    server = Server(("127.0.0.1", 0), PageHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    cfg_path = app / "tureen.json"
    cfg = json.loads(cfg_path.read_text())
    cfg["frontend"]["devUrl"] = origin
    cfg["windows"] = [
        {"label": "main", "title": "Plugin hello"},
        {"label": "second", "title": "Second", "url": "/second.html"},
    ]
    cfg["capabilities"] = [
        {"id": "main", "windows": ["main"], "permissions": ["hello:call", "hello:stream"]},
        {"id": "second", "windows": ["second"], "permissions": ["hello:stream"]},
    ]
    cfg_path.write_text(json.dumps(cfg, indent=2))
    code = run([CLI, "plugin", "lock", "--project", app, "--json"])
    check("project locks with devUrl", code.returncode == 0, code.stdout + code.stderr)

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
    check("dev origin session starts", p.returncode == 0 and bool(sid), p.stdout + p.stderr)
    try:
        if sid:
            def ev(expr, timeout=15, window=None):
                cmd = [CLI, "eval", expr, "--project", app, "--json"]
                if window:
                    cmd += ["--window", window]
                r = run(cmd, env=env, timeout=timeout)
                return last_json(r.stdout).get("result") if r.returncode == 0 else None

            info = {}
            deadline = time.monotonic() + 40
            while time.monotonic() < deadline:
                v = ev("JSON.stringify({state: document.body ? (document.body.dataset.devOrigin || '') : '',"
                       " out: document.getElementById('out') ? document.getElementById('out').textContent : ''})")
                if isinstance(v, str):
                    try:
                        info = json.loads(v)
                        if info.get("state") in ("ok", "error"):
                            break
                    except Exception:
                        pass
                time.sleep(0.2)
            check("dev-origin page uploads, reads streams and uses the binary channel",
                  info.get("state") == "ok" and json.loads(info.get("out") or "{}").get("uploadBytes") == 200000,
                  info)
            check("byte-channel endpoints never hit the page dev server",
                  all(not p.startswith("/__tureen/") for p in seen_paths), seen_paths)
            second = {}
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                state = ev("document.body ? document.body.dataset.second : ''", window="second")
                if state in ("done", "error"):
                    out = ev("document.getElementById('out') ? document.getElementById('out').textContent : ''",
                             window="second")
                    try:
                        second = json.loads(out or "{}")
                    except Exception:
                        second = {"raw": out}
                    break
                time.sleep(0.2)
            check("dev-origin window tokens bind requests to the correct window",
                  second.get("denied") == "E_PERMISSION_DENIED" and
                  second.get("spoof") == 403 and second.get("missing") == 403 and
                  second.get("own") == 410, second)
    finally:
        if sid:
            stop = run([CLI, "session", "stop", sid, "--json"], env=env, timeout=20)
            if stop.returncode != 0:
                print("session stop:", stop.stdout, stop.stderr)
        server.shutdown()
        server.server_close()

print("plugin dev origin: " + ("ok" if not failures else "FAILED: " + ", ".join(failures)))
sys.exit(1 if failures else 0)
