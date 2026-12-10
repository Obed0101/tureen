"""Check installer payloads without installing into the build host."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import time
import zipfile


def output(*cmd, cwd=None):
    return subprocess.check_output(cmd, text=True, cwd=cwd).strip()


def check(args, work):
    build, src = args.build, Path(__file__).resolve().parents[1]
    cli = build / "tureen"
    version = json.loads(output(cli, "version", "--json"))["version"]
    project = work / "project with spaces"
    shutil.copytree(src / "apps/modules", project)
    os.environ.update(TUREEN_HOME=str(work / "store"), SOURCE_DATE_EPOCH="1700000000")
    notices = work / "THIRD_PARTY_NOTICES.txt"
    shutil.copyfile(src / "NOTICES.txt", notices)
    slug = "tureen-modules"
    win_runtime = work / "tureen-runtime.exe"
    if os.getenv("TUREEN_WINDOWS_RUNTIME"):
        shutil.copyfile(os.environ["TUREEN_WINDOWS_RUNTIME"], win_runtime)
    else:
        # An opaque test payload, not evidence of a working Windows runtime.
        win_runtime.write_bytes(b"MZ-test-runtime")
    for target, binary in [("linux-x64", build / "tureen-runtime"), ("windows-x64", win_runtime)]:
        manifest = output(build / "tureen-release", "runtime", "--version", version, "--target", target,
                          "--out", work / "origin", binary, notices)
        subprocess.run(["minisign", "-S", "-s", args.key, "-m", manifest], check=True)
    for fmt in ("tar.gz", "deb", "rpm", "appimage", "zip", "nsis", "msi"):
        windows = fmt in ("zip", "nsis", "msi")
        artifact = Path(json.loads(output(cli, "build", "--project", project, "--target",
                                          "windows-x64" if windows else "linux-x64", "--origin", work / "origin",
                                          "--format", fmt, "--json"))["artifact"])
        dest = work / fmt
        dest.mkdir()
        if fmt == "tar.gz":
            with tarfile.open(artifact) as archive:
                archive.extractall(dest, filter="data")
            exe = dest / slug / slug
        elif fmt == "deb":
            assert output("dpkg-deb", "-f", artifact, "Package") == slug
            assert output("dpkg-deb", "-f", artifact, "Architecture") == "amd64"
            assert output("dpkg-deb", "-f", artifact, "Version") == "0.3.0"
            assert "libwebkit2gtk-4.1-0" in output("dpkg-deb", "-f", artifact, "Depends")
            output("dpkg-deb", "-x", artifact, dest)
            exe = dest / "usr/bin" / slug
        elif fmt == "rpm":
            query = ["rpm", "--dbpath", work / "rpmdb", "-qp"]
            assert output(*query, "--queryformat", "%{ARCH} %{NAME}", artifact) == "x86_64 " + slug
            assert "webkit2gtk4.1" in output(*query, "--requires", artifact)
            output("bash", "-o", "pipefail", "-c", 'rpm2cpio "$1" | cpio -id --quiet', "sh", artifact, cwd=dest)
            exe = dest / "usr/bin" / slug
        elif fmt == "appimage":
            output(artifact, "--appimage-extract", cwd=dest)
            root = dest / "squashfs-root"
            assert (root / "AppImage-LICENSE.txt").read_bytes() == Path(os.environ["TUREEN_APPIMAGE_NOTICES"]).read_bytes()
            output("desktop-file-validate", root / (slug + ".desktop"))
            exe = root / "AppRun"
        elif fmt == "zip":
            with zipfile.ZipFile(artifact) as archive:
                archive.extractall(dest)
        elif fmt == "msi":
            assert slug in output("msiinfo", "export", artifact, "Property")
            output("msiextract", "-C", dest, artifact)
        else:
            output("7z", "x", artifact, "-o" + str(dest))
        assert next(dest.rglob("THIRD_PARTY_NOTICES.txt")).read_bytes() == notices.read_bytes()
        pack = next(dest.rglob(slug + ".tpak")).read_bytes()
        if fmt == "tar.gz":
            expected_pack = pack
        assert pack == expected_pack
        if windows:
            assert next(dest.rglob(slug + ".exe")).read_bytes() == win_runtime.read_bytes()
        else:
            assert exe.read_bytes() == (build / "tureen-runtime").read_bytes()
            env = dict(os.environ, TUREEN_SELFTEST="1", TUREEN_CONSOLE="1", TUREEN_WATCHDOG_MS="60000")
            result = subprocess.check_output([exe], text=True, env=env, timeout=90)
            assert any(json.loads(line[9:])["ok"] for line in result.splitlines() if line.startswith("SELFTEST "))
        lint = {"deb": "lintian", "rpm": "rpmlint"}.get(fmt)
        if lint and shutil.which(lint):
            # Distribution review is separate from the mandatory payload and metadata checks above.
            diagnostics = subprocess.run([lint, artifact], check=False)
            print(f"{lint}: exit {diagnostics.returncode} (advisory)")
        print("PASS:", fmt, flush=True)

    with tarfile.open(build / "tureen-preview-minimal.tar.gz") as archive:
        archive.extractall(work, filter="data")
    preview = work / "tureen-preview-minimal/tureen-preview"
    local_only = work / "local-only"
    local_only.mkdir()
    wrapper = shutil.copy2(preview, local_only)
    result = subprocess.run([wrapper, "--pair"], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=5)
    assert result.returncode == 4 and "without the paired-device transport" in result.stderr
    other = work / "second"
    output(cli, "create", other, "--template", "vanilla")
    for directory in (project, other):
        proc = subprocess.Popen([preview, directory])
        try:
            for _ in range(100):
                result = subprocess.run([cli, "eval", "document.readyState", "--json", "--project", directory],
                                        capture_output=True, text=True, timeout=10)
                if not result.returncode and json.loads(result.stdout).get("result") == "complete":
                    break
                assert proc.poll() is None
                time.sleep(0.2)
            else:
                raise RuntimeError("Preview never opened the project")
        finally:
            proc.terminate()
            proc.wait(timeout=20)
    config = other / "tureen.json"
    for extra, reason in [({"plugins": {"example": {}}}, "custom dev build"),
                          ({"capabilities": [{"id": "main", "windows": ["main"], "permissions": ["fs:read"]}]},
                           "lacks fs"),
                          ({"modules": {"process": {}}}, "lacks process")]:
        config.write_text(json.dumps({"app": {"id": "dev.tureen.test"}, **extra}))
        result = subprocess.run([preview, other], capture_output=True, text=True, timeout=10)
        assert result.returncode == 3 and reason in result.stderr, result.stderr
    print("PASS: shared Preview runner, two projects and three profile refusals")
    for profile in ("standard", "full"):
        with tarfile.open(build / f"tureen-preview-{profile}.tar.gz") as archive:
            archive.extractall(work, filter="data")
        runtime = work / f"tureen-preview-{profile}/tureen-dev-runtime"
        for perm, expected in [("fs:read", 0), ("process:*", 0 if profile == "full" else 3)]:
            config.write_text(json.dumps({"capabilities": [{"id": "main", "windows": ["main"], "permissions": [perm]}]}))
            result = subprocess.run([runtime, "--check-project", other], capture_output=True, text=True)
            assert result.returncode == expected, result.stderr
        print("PASS: Preview " + profile, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--key", type=Path, required=True)
    with tempfile.TemporaryDirectory() as tmp:
        check(parser.parse_args(), Path(tmp))
