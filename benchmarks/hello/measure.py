"""Run on the Linux builder. Persist each observation before the next build."""
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORK = Path(os.environ["work"])
RAW = Path(os.environ["raw"])
RUNS = int(os.environ["BENCH_RUNS"])
if RUNS < 30:
    raise ValueError("at least 30 samples required")


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def du(*paths):
    return {key: int(subprocess.check_output(
        ["du", "-scB1", *extra, *paths], text=True).splitlines()[-1].split()[0])
            for key, extra in (("allocated", []), ("apparent", ["--apparent-size"]))}


def record(profile, kind, **values):
    line = json.dumps({"metric": kind, **values})
    with (RAW / f"{profile}.jsonl").open("a") as f:
        print(line, file=f)
    print(f"SAMPLE {profile} {line}", flush=True)


def measure(profile):
    base = WORK / profile
    launch_error = None
    base.mkdir()
    tureen = profile == "tureen"
    env = os.environ.copy()
    env["CI"] = "true"  # cargo-tauri parses a boolean, not the runner's numeric flag.
    env.pop("CARGO_TARGET_DIR", None)
    env["TUREEN_HOME"] = str(base / "store")
    if profile == "optimized":
        env.update(CARGO_TARGET_DIR=str(base / "shared-target"),
                   CARGO_PROFILE_RELEASE_OPT_LEVEL="z", CARGO_PROFILE_RELEASE_LTO="true",
                   CARGO_PROFILE_RELEASE_STRIP="true", CARGO_PROFILE_RELEASE_PANIC="abort",
                   CARGO_PROFILE_RELEASE_CODEGEN_UNITS="1")
    projects = base / "projects"
    projects.mkdir()
    for i in range(10):
        p = projects / f"hello{i}"
        name = "Hello" if i == 0 else f"Hello{i}"
        identifier = f"dev.tureen.bench.app{i}"
        shutil.copytree(HERE / "web", p / "web")
        if tureen:
            config = json.loads((HERE / "tureen.json").read_text())
            config["app"].update(id=identifier, name=name)
            (p / "tureen.json").write_text(json.dumps(config))
            cmd = [WORK / "bin/tureen", "build", "--project", p, "--origin", WORK / "origin"]
            target = p / "release"
        else:
            shutil.copytree(HERE / "src-tauri", p / "src-tauri")
            manifest = p / "src-tauri/Cargo.toml"
            manifest.write_text(manifest.read_text().replace('name = "hello"', f'name = "{name.lower()}"'))
            conf = manifest.parent / "tauri.conf.json"
            config = json.loads(conf.read_text())
            config.update(identifier=identifier, productName=name)
            conf.write_text(json.dumps(config))
            lock = RAW / "Cargo.lock"
            if lock.exists():
                shutil.copyfile(lock, manifest.parent / "Cargo.lock")
            # Cargo updates the root package name in the lock for each project.
            run("cargo", "metadata", "--format-version", "1", "--filter-platform", "x86_64-unknown-linux-gnu",
                cwd=manifest.parent, env=env,
                stdout=subprocess.DEVNULL)
            if not lock.exists():
                shutil.copy(manifest.parent / "Cargo.lock", lock)
            target = Path(env.get("CARGO_TARGET_DIR", manifest.parent / "target"))
            cmd = ["cargo", "tauri", "build", "--bundles", "deb", "--", "--locked"]
        start = time.monotonic()
        run(*cmd, cwd=p, env=env)
        record(profile, "first-build-ms", project=i, value=1000*(time.monotonic()-start))
        if i == 0:
            installed = base / "installed"
            installed.mkdir()
            if tureen:
                pkg, = target.glob("*.tar.gz")
                with tarfile.open(pkg) as archive:
                    archive.extractall(installed, filter="data")
                exe, = (x for x in installed.rglob("*") if x.is_file() and os.access(x, os.X_OK))
                # Keep the extra installer outside the ten development trees.
                deb_out = base / "installer"
                run(*cmd, "--format", "deb", "--out", deb_out, cwd=p, env=env)
                deb, = deb_out.glob("*.deb")
            else:
                pkg, = target.glob("release/bundle/deb/*.deb")
                run("dpkg-deb", "-x", pkg, installed)
                exe, = (installed / "usr/bin").iterdir()
                deb = pkg
            record(profile, "size", package=pkg.stat().st_size, deb=deb.stat().st_size, installed=du(installed),
                   binary=exe.stat().st_size)
        if i == 0 and os.environ.get("COMPARE_FOOTPRINT_ONLY") != "1":
            # Full native rebuild repetitions are an independent long job.
            # Never pool first-build observations from different cache states.
            if tureen or os.environ.get("REPEAT_NATIVE_CLEAN") == "1":
                for sample in range(RUNS + 1):
                    with tempfile.TemporaryDirectory(dir=base) as fresh:
                        fresh = Path(fresh)
                        shutil.copytree(p / "web", fresh / "web")
                        clean_env = env.copy()
                        if tureen:
                            shutil.copy(p / "tureen.json", fresh)
                            clean_cmd = [cmd[0], "build", "--project", fresh, "--origin", WORK / "origin"]
                        else:
                            shutil.copytree(p / "src-tauri", fresh / "src-tauri",
                                            ignore=shutil.ignore_patterns("target", "gen"))
                            clean_env["CARGO_TARGET_DIR"] = str(fresh / "target")
                            clean_cmd = cmd
                        for state in (["empty-store", "warm-global"] if tureen else ["warm-global"]):
                            if state == "empty-store":
                                clean_env["TUREEN_HOME"] = str(fresh / "cold-store")
                            elif tureen:
                                # Use the populated global store, but start with fresh project output.
                                clean_env["TUREEN_HOME"] = str(fresh / "warm-store")
                                shutil.copytree(env["TUREEN_HOME"], clean_env["TUREEN_HOME"])
                                (fresh / "release").rename(fresh / "previous-output")
                                (fresh / "tureen.lock").rename(fresh / "previous.lock")
                            start = time.monotonic()
                            run(*clean_cmd, cwd=fresh, env=clean_env, stdout=subprocess.DEVNULL)
                            if sample:
                                record(profile, f"clean-{state}-ms", sample=sample,
                                       value=1000*(time.monotonic()-start))
            page = p / "web/index.html"
            original = page.read_bytes()
            for sample in range(RUNS + 1):
                page.write_bytes(original + f"<!-- edit {sample} -->".encode())
                start = time.monotonic()
                run(*cmd, cwd=p, env=env, stdout=subprocess.DEVNULL)
                if sample:
                    record(profile, "incremental-ms", sample=sample, value=1000*(time.monotonic()-start))
            try:
                run("sudo", "unshare", "--net", "--", "setpriv", f"--reuid={os.getuid()}",
                    f"--regid={os.getgid()}", "--init-groups", "env", f"HOME={base}", f"raw={RAW}",
                    "xvfb-run", "-a", "python3", HERE / "launch.py", exe, profile, str(RUNS))
            except subprocess.CalledProcessError as exc:
                # One missing page mark must not discard the independent storage series.
                launch_error = exc
        paths = ([projects, base / "store", WORK / "bin/tureen"] if tureen else
                 [projects, Path(env["CARGO_HOME"]), Path(env["RUSTUP_HOME"])])
        if profile == "optimized":
            paths.append(base / "shared-target")
        record(profile, "storage", projects=i+1, total=du(*paths), parts=[du(path) for path in paths])
        if i < 9:
            # Each default project has a separate native target. Reserve the
            # observed project size plus 1 GiB for temporary linker outputs.
            needed = du(p)["allocated"] + 1024**3
            free = shutil.disk_usage(base).free
            if free < needed:
                raise RuntimeError(f"next project needs {needed} bytes including headroom; {free} free")
    if launch_error is not None:
        raise launch_error


failed = []
for variant in (["tureen"] if os.environ["host"] == "tureen" else ["optimized", "default"]):
    try:
        measure(variant)
    except (RuntimeError, subprocess.CalledProcessError) as error:
        print(f"{variant}: {error}", flush=True)
        failed.append(variant)
if failed:
    raise SystemExit("incomplete profiles: " + ", ".join(failed))
