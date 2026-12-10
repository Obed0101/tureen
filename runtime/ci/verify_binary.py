"""Static checks for release runtime executables, never the development CLI."""
import re
import subprocess
import sys
from pathlib import Path

MARKERS = ("tureen_dev_bridge_js", "__tureen_dev", "TUREEN_DEV_SOCKET", "TUREEN_DEV_TOKEN",
           "TUREEN_DEV_URL", "tureen_dev_eval", "tools/list", "dev.install", "dev.eval",
           "dev.call", "BEGIN PRIVATE KEY", "BEGIN OPENSSH PRIVATE KEY", "BEGIN EC PRIVATE KEY")


def scan_graph(build):
    commands = subprocess.check_output(["ninja", "-C", build, "-t", "commands", "tureen-runtime"], text=True)
    check_commands(commands)


def check_commands(commands):
    graph = commands.replace("\\", "/")
    if "apps/runtime/main.cpp" not in graph:
        raise ValueError("missing release runtime in build graph")
    for source in ("apps/devruntime/", "dev_bridge.js", "dev_bridge_js.cpp", "cli/src/mcp.cpp",
                   "cli/src/dev.cpp", "cli/src/session.cpp", "src/pairing/", "cli/src/pair.cpp",
                   "cli/src/local_device.cpp", "cli/src/worker.cpp", "cli/src/worker_tls.cpp"):
        if source in graph:
            raise ValueError("prohibited release build dependency: " + source)


def scan(path):
    data = Path(path).read_bytes()
    if not data.startswith((b"\x7fELF", b"MZ")):
        raise ValueError(f"{Path(path).name}: expected ELF or PE")
    hits = [s for s in MARKERS if any(s.encode(enc) in data for enc in ("ascii", "utf-16-le"))]
    if re.search(rb"\x00(?:listen|accept4?)(?:@[^\x00]*)?\x00", data):
        hits.append("listener symbol")
    if hits:
        raise ValueError(f"{Path(path).name}: prohibited release markers: {', '.join(hits)}")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--graph":
        scan_graph(sys.argv[2])
        sys.exit(0)
    if len(sys.argv) < 2:
        sys.exit("expected at least one runtime executable")
    for p in sys.argv[1:]:
        scan(p)
