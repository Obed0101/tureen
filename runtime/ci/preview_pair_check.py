"""Exercise the extracted Preview entry point with the optional paired transport on loopback."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tarfile
import tempfile


def endpoint():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return "127.0.0.1:" + str(sock.getsockname()[1])


def line(proc):
    if not select.select([proc.stdout], [], [], 30)[0]:
        raise RuntimeError("timed out waiting for Preview")
    return proc.stdout.readline()


def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        proc.wait(10)


def main(archive, tmp, children):
    with tarfile.open(archive) as t:
        t.extractall(tmp, filter="data")
    bundle = tmp / "tureen-preview-minimal"
    cli, preview = bundle / "tureen", bundle / "tureen-preview"
    project = tmp / "demo"
    subprocess.run([cli, "create", project], check=True)
    app = json.loads((project / "tureen.json").read_text())["app"]["id"]

    def start(args, role):
        p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                             text=True, env=dict(os.environ, XDG_DATA_HOME=str(tmp / role)))
        children.callback(stop, p)
        return p

    host = start([cli, "pair", "--project", project, "--bind", endpoint(), "--payload"], "host")
    offer = line(host)
    if not offer:
        raise RuntimeError("host did not produce a pairing offer")
    host.stdin.write("yes\n")
    host.stdin.flush()
    device = start([preview, "--pair"], "device")
    device.communicate(offer + "yes\n", timeout=20)
    assert device.returncode == 0 and host.wait(10) == 0
    address = endpoint()
    server = start([preview, "--serve", app, address], "device")
    assert line(server).strip() == "listening " + address
    dev = start([cli, "dev", "--project", project, "--devices", address], "host")
    assert line(dev).split()[::2] == ["applied", "1"]
    (project / "web/style.css").write_text("body { color: navy; }")
    assert line(dev).split()[::2] == ["applied", "2"]
    print("PASS: packaged Preview paired on loopback; WebView acknowledged initial snapshot and CSS update")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as d, ExitStack() as processes:
        main(sys.argv[1], Path(d), processes)
