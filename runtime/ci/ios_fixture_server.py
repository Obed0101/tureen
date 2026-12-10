"""One device probe over an operator-provided loopback tunnel, never a LAN listener."""
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

web, port, nonce, ready = sys.argv[1:]
origin = "http://localhost:" + port


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass  # Do not record device addresses or probe tokens.

    def do_GET(self):
        if self.headers.get("Host") != "localhost:" + port:
            return self.send_error(403)
        pages = {"/index.html?probe=" + nonce: ("index.html", "text/html"),
                 "/asset.txt": ("asset.txt", "text/plain"), "/check.js": ("check.js", "text/javascript")}
        if self.path not in pages:
            return self.send_error(404)
        name, mime = pages[self.path]
        data = (Path(web) / name).read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        results = {"/result/" + nonce + "/pass": 0, "/result/" + nonce + "/fail": 1}
        if self.headers.get("Origin") != origin or self.path not in results:
            return self.send_error(403)
        self.server.result = results[self.path]
        self.send_response(204)
        self.end_headers()


with HTTPServer(("127.0.0.1", int(port)), Fixture) as server:
    Path(ready).touch(exist_ok=False)
    server.result = None
    while server.result is None:
        server.handle_request()
    sys.exit(server.result)
