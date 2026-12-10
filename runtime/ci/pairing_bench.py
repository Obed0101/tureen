"""Two independent device profiles; measure write to both WebView acknowledgments."""
import errno
import json
import os
from pathlib import Path
import queue
import signal
import socket
import subprocess as sp
import sys
import tempfile
import threading
import time

from devloop_bench import summary
from sockets import listeners, sample_idle_dev


def port(ip="127.0.0.1"):
    with socket.socket() as sock:
        sock.bind((ip, 0))
        return ip + ":" + str(sock.getsockname()[1])


def observe(proc, endpoint=None):
    seen = listeners(proc.pid)
    expected = {("tcp", endpoint)} if endpoint else set()
    assert proc.poll() is None and seen == expected, "unexpected process-tree listeners or exit"
    return ["tcp:loopback" if ep.startswith("127.") else "tcp:non-loopback (redacted)" for _, ep in seen]


def closed(endpoint):
    host, port = endpoint.split(":")
    with socket.socket() as probe:
        probe.settimeout(2)
        assert probe.connect_ex((host, int(port))) == errno.ECONNREFUSED, "expected connection refusal"
    return "connection refused"


def main(cli, device, runs, lifecycle_path):
    children = []
    lifecycle = {"scope": "Linux, same machine; ss process-tree samples and local TCP probes"}
    with tempfile.TemporaryDirectory() as tmp:
        def start(cmd, profile, **overrides):
            p = sp.Popen(cmd, stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL, text=True,
                         env=dict(os.environ, XDG_DATA_HOME=tmp + "/" + profile, **overrides))
            children.append(p)
            return p

        project = tmp + "/demo"
        sp.run([cli, "create", project], check=True, stdout=sp.DEVNULL)
        app = json.loads(Path(project, "tureen.json").read_text())["app"]["id"]
        # Independent observation: the page sets its title from computed style.
        # A mere frame receipt or DOM acknowledgment cannot satisfy this check.
        Path(project, "web/main.js").write_text(
            "function sample(){document.title='preview '+getComputedStyle(document.body).color;"
            "requestAnimationFrame(sample)}sample()"
        )
        interfaces = json.loads(sp.check_output(["ip", "-j", "-4", "address", "show", "scope", "global"]))
        ip = next(a["local"] for iface in interfaces for a in iface["addr_info"])
        endpoints, servers = [], []
        try:
            # Leave a real invitation unanswered while the other scenarios run.
            def invite():
                ep = port(ip)
                p = start([cli, "pair", "--project", project, "--bind", ep, "--payload"], "host")
                offer = json.loads(p.stdout.readline())
                assert offer["address"] == ep
                return p, ep, offer["expires"]

            expiring, exp_ep, expires = invite()
            lifecycle["expiring_offer"] = observe(expiring, exp_ep)
            cancelled, cancel_ep, _ = invite()
            lifecycle["pending_offer"] = observe(cancelled, cancel_ep)
            cancelled.terminate()
            assert cancelled.wait(5) == -signal.SIGTERM
            lifecycle["after_cancel"] = closed(cancel_ep)

            # A normal local dev session must not silently opt into pairing.
            local = start([cli, "dev", "--no-vite", "--project", project], "host")
            lifecycle["idle_static_dev"] = sample_idle_dev(cli, project, local)
            local.terminate()
            local.wait(15)
            lifecycle["enrollments"] = []
            for i in range(2):
                pair_ep = port()
                args = [cli, "pair", "--project", project, "--bind", pair_ep, "--payload"]
                extra_env = {}
                if i == 1:
                    # Record host-side USB setup/teardown without contacting adb or any hardware.
                    adb = Path(tmp, "adb")
                    adb.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$ADB_CALLS"\n')
                    adb.chmod(0o700)
                    extra_env = {"PATH": tmp + os.pathsep + os.environ["PATH"], "ADB_CALLS": tmp + "/calls"}
                    args.append("--usb")
                pair = start(args, "host", **extra_env)
                offer = pair.stdout.readline()
                assert offer and json.loads(offer)["project"] == app
                enrollment = {"offer_listeners": observe(pair, pair_ep)}
                pair.stdin.write("yes\n")
                pair.stdin.flush()
                wrong = json.loads(offer)
                wrong["pin"] = "0" * 64
                rejected = start([device, "--pair"], str(i))
                rejected.communicate(json.dumps(wrong) + "\nyes\n", timeout=15)
                assert rejected.returncode != 0 and pair.poll() is None
                client = start([device, "--pair"], str(i))
                client.communicate(offer + "yes\n", timeout=15)
                assert client.returncode == 0 and pair.wait(15) == 0
                enrollment["after_pair"] = closed(pair_ep)
                lifecycle["enrollments"].append(enrollment)
                if i == 1:
                    target = "tcp:" + pair_ep.split(":")[1]
                    assert Path(tmp, "calls").read_text().splitlines() == [
                        f"-d reverse --no-rebind {target} {target}", f"-d reverse --remove {target}"]
                for directory in [tmp + "/host", tmp + "/" + str(i)]:
                    grants = list(Path(directory, "tureen-pairing").glob("*-*"))
                    assert grants and all(f.stat().st_mode & 0o777 == 0o600 for f in grants)
                endpoint = port(ip)
                server = start([device, "--serve", app, endpoint], str(i))
                assert server.stdout.readline().strip() == "listening " + endpoint
                enrollment["serving_before_connect"] = observe(server, endpoint)
                if i == 0:
                    server.terminate()
                    assert server.wait(10) == -signal.SIGTERM
                    enrollment["after_serve_stop"] = closed(endpoint)
                    server = start([device, "--serve", app, endpoint], str(i))
                    assert server.stdout.readline().strip() == "listening " + endpoint
                endpoints.append(endpoint)
                servers.append(server)

            host = start([cli, "dev", "--project", project, "--devices", ",".join(endpoints)], "host")
            q = queue.Queue()
            def read():
                for line in host.stdout:
                    q.put(line.strip().split())
            threading.Thread(target=read, daemon=True).start()
            def both(n):
                pins = set()
                while len(pins) < 2:
                    op, pin, seq = q.get(timeout=25)
                    assert op == "applied" and int(seq) == n
                    pins.add(pin)
                return pins
            pins = both(1)
            lifecycle["active_host"] = observe(host)
            lifecycle["active_devices"] = [observe(s, ep) for s, ep in zip(servers, endpoints)]
            ms = []
            for n in range(2, 2 + runs):
                t = time.monotonic()
                with open(Path(project, "web/style.css"), "a") as f:
                    f.write(f"\nbody {{color:rgb({n % 255},12,34)}}\n")
                assert both(n) == pins
                deadline = time.monotonic() + 5
                title = rf"^preview rgb\({n % 255}, 12, 34\)$"
                while True:
                    matches = sp.run(["xdotool", "search", "--onlyvisible", "--name", title],
                                     capture_output=True, text=True)
                    if len(matches.stdout.splitlines()) == 2:
                        break
                    if time.monotonic() >= deadline:
                        raise AssertionError("CSS did not become visible in both windows")
                    time.sleep(.01)
                ms.append((time.monotonic()-t)*1000)
            stats = summary(ms)
            print(json.dumps({"devices": 2, "transport": "TCP/TLS same-machine LAN address", "both_applied_ms": stats}), flush=True)
            assert stats["p95"] < 1000
            for pin in pins:
                p = start([cli, "unpair", pin, "--project", project], "host")
                p.communicate("yes\n", timeout=5)
                assert p.returncode == 0
            p = start([cli, "devices", "--json", "--project", project], "host")
            assert json.loads(p.communicate(timeout=5)[0])["devices"] == [] and p.returncode == 0
            lifecycle["after_revoke"] = []
            for server, endpoint in zip(servers, endpoints):
                assert server.wait(timeout=15) == 0
                lifecycle["after_revoke"].append(closed(endpoint))
            host.terminate()
            host.wait(10)
            assert expiring.wait(timeout=125) == 6 and time.time() >= expires
            lifecycle["after_expiry"] = closed(exp_ep)
        finally:
            for p in reversed(children):
                if p.poll() is None:
                    p.terminate()
                    p.wait(timeout=8)
    lifecycle_path.write_text(json.dumps(lifecycle, indent=2) + "\n")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]), Path(sys.argv[4]))
