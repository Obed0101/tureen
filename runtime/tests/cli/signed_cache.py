"""Run with a disposable signed-key build. No external service is used."""
import functools
import gzip
import http.server
import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import sys
import tarfile
import tempfile
import threading
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ci"))
from dist_check import make_ca

tureen, release, key = sys.argv[1:]


def cli(*args, code=0):
    result = subprocess.run([tureen, *args, "--json"], capture_output=True, text=True, timeout=20)
    assert result.returncode == code, (args, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


class Chunks(http.server.SimpleHTTPRequestHandler):
    valid = True

    def do_GET(self):
        body = Path(self.translate_path(self.path)).read_bytes()
        self.send_response(200)
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        size = f"{len(body):x}".encode() + (b";test=1" if self.valid else b"x")
        self.wfile.write(size + b"\r\n" + body + b"\r\n0\r\n\r\n")


with tempfile.TemporaryDirectory() as temp:
    w = Path(temp)
    origin = w / "origin"
    os.environ["TUREEN_HOME"] = str(w / "cache")
    runtime = w / "tureen-runtime"
    runtime.write_bytes(b"test runtime")
    runtime.chmod(0o755)
    manifest = subprocess.check_output(
        [release, "runtime", "--version", "0.6.0", "--target", "linux-x64", "--out", origin, runtime],
        text=True).strip()
    subprocess.run(["minisign", "-S", "-s", key, "-m", manifest], check=True)
    ca, cert, tls_key = make_ca(str(w / "tls"))
    os.environ["TUREEN_CA_FILE"] = ca
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Chunks, directory=origin))
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, tls_key)
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    fetch = ["runtime", "fetch", "--target", "linux-x64", "--flavor", "release", "--no-lock"]
    url = f"https://localhost:{server.server_port}"
    try:
        Chunks.valid = False
        assert cli(*fetch, "--origin", url, code=5)["error"]["code"] == "E_NETWORK"
        Chunks.valid = True
        cli(*fetch, "--origin", url)
    finally:
        server.shutdown()
        server.server_close()
    cli(*fetch, "--offline")
    project = w / "app"
    cli("create", project)
    outside = w / "outside"
    outside.mkdir()
    (project / ".tureen").symlink_to(outside)
    output = cli("build", "--project", project, "--offline", "--target", "linux-x64")
    assert not list(outside.iterdir())
    with tarfile.open(output["artifact"]) as archive:
        assert any(t.isfile() and archive.extractfile(t).read() == runtime.read_bytes() for t in archive)
    # Invalid offsets must fail before indexing the local header or inflating.
    package = w / "bad.zip"
    with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("entry", b"payload")
    original = package.read_bytes()
    central = original.index(b"PK\x01\x02")
    for field in (42, 20):  # local header offset, compressed size
        data = bytearray(original)
        data[central + field:central + field + 4] = b"\xff" * 4
        package.write_bytes(data)
        error = cli("publish", package, "--no-sign", code=1)["error"]
        assert error["code"] == "E_PACKAGE" and "not a zip archive" in error["message"]
    # Both tar text fields can fill their entire width without a NUL.
    header = bytearray(512)
    header[:100] = b"n" * 100
    header[345:500] = b"p" * 155
    header[124:136] = b"000000000008"
    package = w / "bad.tar.gz"
    package.write_bytes(gzip.compress(header))
    error = cli("publish", package, "--no-sign", code=1)["error"]
    assert error["code"] == "E_PACKAGE" and error["message"] == "corrupt tar entry " + "p" * 155 + "/" + "n" * 100
    os.environ["TUREEN_BUILD_CWD"] = str(outside)
    cli("build", "--project", project, "--offline", "--target", "linux-x64",
        "--sign-command", 'test "$PWD" != "$TUREEN_BUILD_CWD" && test -f')
    dev = w / "tureen-dev-runtime"
    dev.write_text("#!/bin/sh\nprintf '{}\\n'\n")
    dev.chmod(0o755)
    dev_manifest = subprocess.check_output(
        [release, "runtime", "--flavor", "dev", "--version", "0.6.0", "--target", "linux-x64",
         "--out", origin, dev], text=True).strip()
    subprocess.run(["minisign", "-S", "-s", key, "-m", dev_manifest], check=True)
    cli("runtime", "fetch", "--flavor", "dev", "--target", "linux-x64", "--origin", origin, "--no-lock")
    isolated = w / "cli"
    isolated.mkdir()
    tureen = str(shutil.copy2(tureen, isolated))
    env = {**os.environ, "PATH": str(isolated), "TUREEN_DEV_RUNTIME": ""}

    def selected():
        return json.loads(subprocess.check_output(
            [tureen, "info", "--project", project, "--json"], env=env, timeout=10))["devRuntime"]["path"]

    selected_path = Path(selected())
    assert selected_path.read_bytes() == dev.read_bytes()
    selected_path.chmod(0o755)
    selected_path.write_text("#!/bin/sh\nexit 0\n")
    assert selected() is None
    config = project / "tureen.json"
    config.write_text('{"app":{"id":"dev.tureen.test","name":"Test","version":"bad/path"}}')
    assert cli("build", "--project", project, code=3)["error"]["code"] == "E_CONFIG"
    config.write_text('{"frontend":{"dist":"linked"}}')
    (project / "linked").symlink_to(outside)
    assert cli("build", "--project", project, code=3)["error"]["code"] == "E_NO_DIST"
    index = next((w / "cache" / "index").rglob("release.json"))
    index.write_bytes(index.read_bytes() + b" ")
    cli(*fetch, "--offline", code=9)
    print("signed store, chunk framing and package isolation: ok")
