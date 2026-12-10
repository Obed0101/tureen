#!/usr/bin/env python3
"""Sample listeners in the app process tree, including WebKit helpers.
Platform IPC belongs to the surrounding desktop session. Every listener
owned by the app or its helpers is unexpected, regardless of its name.
`--dev-worker` samples an idle dev session and an idle worker for TCP/UDP."""
import os, re, socket, subprocess, sys, tempfile, time
from contextlib import contextmanager
from pathlib import Path

from devloop_bench import wait_for

def tree(root):
    kids = {}
    for p in os.listdir("/proc"):
        if not p.isdigit():
            continue
        try:
            ppid = int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1])
        except (OSError, IndexError):
            continue
        kids.setdefault(ppid, []).append(int(p))
    out, todo = set(), [root]
    while todo:
        p = todo.pop()
        out.add(p)
        todo.extend(kids.get(p, []))
    return out

def comm(pid):
    try:
        return open(f"/proc/{pid}/comm").read().strip()
    except OSError:
        return "?"

def listeners(root):
    """Current TCP/UDP listeners owned by a process or its descendants."""
    pids = tree(root)
    lines = subprocess.check_output(["ss", "-lntupH"], text=True).splitlines()
    return {(line.split()[0], line.split()[4]) for line in lines
            if pids.intersection(map(int, re.findall(r"pid=(\d+)", line)))}


def sample_idle_dev(cli, project, proc):
    wait_for(cli, project, "document.readyState", "complete", 45)
    for _ in range(10):
        assert proc.poll() is None and not listeners(proc.pid), "unexpected idle dev listener or exit"
        time.sleep(.2)
    assert proc.poll() is None
    return {"samples": 10, "tcp_udp_listeners": 0}


@contextmanager
def running(cmd, env):
    proc = subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL)
    try:
        yield proc
    finally:
        proc.terminate()
        proc.wait(15)


def dev_worker(cli):
    with tempfile.TemporaryDirectory() as tmp:
        project = str(Path(tmp, "app"))
        subprocess.run([cli, "create", project], check=True, stdout=subprocess.DEVNULL)
        with running([cli, "dev", "--no-vite", "--project", project], os.environ) as dev:
            result = sample_idle_dev(cli, project, dev)
            print(f"static dev runtime and helpers: {result['samples']} samples, 0 TCP/UDP listeners")

        cert, key = [str(Path(tmp, name)) for name in ("cert", "key")]
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                        "-nodes", "-days", "1", "-subj", "/CN=worker", "-keyout", key, "-out", cert],
                       stderr=subprocess.DEVNULL, check=True)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = str(sock.getsockname()[1])
        env = dict(os.environ, TUREEN_HOME=tmp + "/store", TUREEN_WORKER_CERT=cert, TUREEN_WORKER_KEY=key)
        expected = {("tcp", "127.0.0.1:" + port)}
        with running([cli, "worker", "serve", "--port", port, "--peer", "0" * 64,
                      "--project-id", "dev.tureen.test"], env) as worker:
            deadline = time.monotonic() + 10
            while not listeners(worker.pid):
                assert worker.poll() is None and time.monotonic() < deadline, "worker not observable"
                time.sleep(.1)
            for _ in range(10):
                assert listeners(worker.pid) == expected, "unexpected worker listener"
                time.sleep(.2)
            print("idle worker: 10 samples, 1 TCP loopback listener, 0 UDP listeners")


if __name__ == "__main__":
    if sys.argv[1] == "--dev-worker":
        dev_worker(sys.argv[2])
        sys.exit(0)
    env = dict(os.environ, TUREEN_SELFTEST="1")
    if sys.argv[1] != "--existing-display":
        os.execvp("xvfb-run", ["xvfb-run", "-a", "-s", "-screen 0 1280x800x24", sys.executable,
                               __file__, "--existing-display", *sys.argv[1:]])
    args = sys.argv[2:]
    proc = subprocess.Popen(args, env=env)
    display = re.fullmatch(r":([0-9]+)(?:\.0)?", env.get("DISPLAY", ""))
    x_socket = "/tmp/.X11-unix/X" + display[1] if display else None
    platform = set()
    seen, samples, names = {}, 0, set()
    while proc.poll() is None:
        pids = tree(proc.pid)
        names.update(comm(p) for p in pids)
        for flags, kind in (("-lntupH", "inet"), ("-lxpH", "unix")):
            res = subprocess.run(["ss", flags], capture_output=True, text=True, check=True).stdout
            for line in res.splitlines():
                owners = {int(x) for x in re.findall(r"pid=(\d+)", line)}
                cols = line.split()
                if owners & pids:
                    key = (kind, cols[0], cols[4])
                    seen[key] = ", ".join(sorted(comm(p) for p in owners & pids))
                elif kind == "unix" and cols[4].removeprefix("@") == x_socket and owners:
                    platform.add(cols[4])
        samples += 1
        # Short self-tests can complete in less than two 200 ms intervals.
        # Take the first three snapshots in a burst, then sample steady state.
        time.sleep(0.02 if samples < 3 else 0.2)
    print(f"app: {os.path.basename(args[0])}, exit {proc.returncode}, samples {samples}")
    print("processes seen: " + ", ".join(sorted(n for n in names if n not in ("xvfb-run", "Xvfb", "sh", "?"))))
    inet = [k for k in seen if k[0] == "inet"]
    unix = [k for k in seen if k[0] == "unix"]
    print(f"listening TCP/UDP sockets: {len(inet)}")
    for k in inet:
        print(f"  {k[1]} {k[2]} ({seen[k]})")
    print(f"listening Unix sockets: {len(unix)}")
    for k in unix:
        print(f"  {k[2]} ({seen[k]}, unexpected)")
    print("display IPC outside app tree: " + ", ".join(sorted(platform)))
    sys.exit(1 if seen or proc.returncode != 0 or samples < 3 else 0)
