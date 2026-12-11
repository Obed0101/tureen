"""Run on a disposable Linux builder from run-linux.sh. One app per machine.

Every observation is written to $raw before the next step. A failed step is
recorded in failures.jsonl and never as a zero.
"""
import json
import os
import shutil
import subprocess
import sys
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
WORK = Path(os.environ["work"])
RAW = Path(os.environ["raw"])
APP = os.environ["app"]
HOSTS = os.environ.get("hosts", "tauri tureen").split()
RUNS = int(os.environ["BENCH_RUNS"])
DEADLINE = float(os.environ["BENCH_DEADLINE"])
CONFIG = json.loads((HERE / "apps.json").read_text())[APP]
SOURCE = WORK / "source"
UID, GID = os.getuid(), os.getgid()


def record(profile, metric, **values):
    line = json.dumps({"metric": metric, **values})
    with (RAW / f"{profile}.jsonl").open("a") as f:
        print(line, file=f)
    print(f"SAMPLE {profile} {line}", flush=True)


def failure(profile, step, error):
    line = json.dumps({"profile": profile, "step": step, "error": str(error)[-2000:]})
    with (RAW / "failures.jsonl").open("a") as f:
        print(line, file=f)
    print(f"FAILED {line}", flush=True)


def offline(cmd, env):
    """Run without network as the current user, keeping the environment."""
    return ["sudo", "unshare", "--net", "--", "setpriv", f"--reuid={UID}", f"--regid={GID}",
            "--init-groups", "env", "-i", *(f"{k}={v}" for k, v in env.items() if k.isidentifier()),
            *map(str, cmd)]


def timed(cmd, cwd, env, net=False, log=None):
    """Return wall milliseconds of a command; network only when net is True."""
    full = list(map(str, cmd)) if net else offline(cmd, dict(env, CARGO_NET_OFFLINE="true"))
    out = open(log, "ab") if log else None
    start = time.monotonic()
    try:
        subprocess.run(full, cwd=cwd, env=env, check=True, stdout=out, stderr=subprocess.STDOUT if out else None)
    finally:
        if out:
            out.close()
    return 1000 * (time.monotonic() - start)


def du(*paths, exclude=()):
    extra = [f"--exclude={e}" for e in exclude]
    return {key: int(subprocess.check_output(
        ["du", "-scB1", *flags, *extra, *map(str, paths)], text=True).splitlines()[-1].split()[0])
            for key, flags in (("allocated", []), ("apparent", ["--apparent-size"]))}


def instrument(project, tauri):
    """Add the shared page script and, for Tauri, the `record` command."""
    public = project / CONFIG["public"]
    public.mkdir(parents=True, exist_ok=True)
    shutil.copy(REPO / "benchmarks/hello/web/measure.js", public / "bench-measure.js")
    html = project / CONFIG["html"]
    text = html.read_text()
    if "<head>" not in text:
        raise RuntimeError(f"no <head> in {html}")
    html.write_text(text.replace("<head>", f'<head>\n    <script src="{CONFIG["script"]}"></script>', 1))
    if not tauri:
        return
    marker = "tauri::generate_handler!["
    handler = project / CONFIG["handler"]
    source = handler.read_text()
    if source.count(".invoke_handler(" + marker) != 1:
        raise RuntimeError(f"expected one invoke handler in {handler}")
    marker = ".invoke_handler(" + marker
    handler.write_text(source.replace(marker, marker + "bench::record, ", 1) +
                        "\nmod bench {\n    #[tauri::command]\n"
                        "    pub fn record(message: String) {\n        println!(\"{message}\");\n    }\n}\n")


def install(profile, project, env):
    ms = timed(CONFIG["install"], project, env, net=True, log=RAW / f"{profile}-install.log")
    record(profile, "install-ms", value=ms)
    record(profile, "node-modules", size=du(project / "node_modules"))
    if CONFIG.get("prefetch"):
        # Untimed, with network: lets build-time downloads fill their caches.
        timed(CONFIG["prefetch"], project, env, net=True, log=RAW / f"{profile}-prefetch.log")


def screenshot(profile, exe, base):
    """One screen capture after ten seconds, as evidence that the app renders."""
    home = base / "home"
    home.mkdir(parents=True, exist_ok=True)
    # Optional clicks (window coordinates from apps.json), one capture after each.
    clicks = "".join(
        f'xdotool search --sync --onlyvisible --name "$3" | head -1 | '
        f'xargs -I@ xdotool mousemove --window @ {x} {y} click 1; sleep 3; '
        f'xwd -root -silent | convert xwd:- "$2-click{i}.png"; '
        for i, (x, y) in enumerate(CONFIG.get("clicks", []), 1))
    script = ('"$1" > "$2.console.txt" 2>&1 & pid=$!; sleep 10; '
              'xwd -root -silent | convert xwd:- "$2.png"; ' + clicks + 'kill $pid; wait $pid || true')
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "LANG": "C.UTF-8", "TUREEN_CONSOLE": "1"}
    subprocess.run(offline(["dbus-run-session", "--", "xvfb-run", "-a", "-s", "-screen 0 1024x768x24",
                            "bash", "-c", script, "shot", exe, RAW / f"{profile}-screen",
                            CONFIG.get("title", "")], env), check=True)


def package_sizes(profile, deb, base):
    installed = base / "installed"
    shutil.rmtree(installed, ignore_errors=True)
    subprocess.run(["dpkg-deb", "-x", deb, installed], check=True)
    exes = [(installed / "usr/bin" / name).resolve() for name in os.listdir(installed / "usr/bin")]
    if len(exes) != 1:
        raise RuntimeError(f"expected one executable in usr/bin, found {exes}")
    exe = exes[0]
    record(profile, "package", deb=deb.stat().st_size, installed=du(installed), binary=exe.stat().st_size,
           tpak=sum(p.stat().st_size for p in installed.rglob("*.tpak")))
    return exe


def series(profile, project, cmd, env):
    """Append one comment to the registered frontend file, then rebuild."""
    edit = project / CONFIG["edit"]
    original = edit.read_bytes()
    try:
        for sample in range(RUNS + 1):
            if time.time() > DEADLINE:
                failure(profile, "incremental-ms", f"time budget reached before sample {sample}")
                return
            edit.write_bytes(original + f"\n/* edit {sample} */\n".encode())
            ms = timed(cmd, project, env, log=RAW / f"{profile}-incremental.log")
            if sample:
                record(profile, "incremental-ms", sample=sample, value=ms)
    finally:
        edit.write_bytes(original)


def launches(profile, exe, base):
    if time.time() + 20 * 60 > DEADLINE:
        failure(profile, "launch", "time budget reached before launches")
        return
    home = base / "home"
    home.mkdir(parents=True, exist_ok=True)
    env = {"PATH": os.environ["PATH"], "HOME": str(home), "raw": str(RAW), "LANG": "C.UTF-8"}
    subprocess.run(offline(["dbus-run-session", "--", "xvfb-run", "-a", "python3",
                            REPO / "benchmarks/hello/launch.py", exe, profile, RUNS], env), check=True)


def step(profile, name, fn, *args):
    try:
        return fn(*args)
    except Exception as error:  # Record and continue with independent steps.
        traceback.print_exc()
        failure(profile, name, error)
        return None


def tauri_env():
    env = os.environ.copy()
    env["CI"] = "true"  # cargo-tauri parses a boolean.
    env.pop("CARGO_TARGET_DIR", None)
    return env


def tauri_cmd(project, *args):
    cmd = [project / "node_modules/.bin/tauri", "build", *args]
    conf = json.loads((project / "src-tauri/tauri.conf.json").read_text())
    if conf.get("bundle", {}).get("createUpdaterArtifacts"):
        override = project / "bench-override.json"
        override.write_text(json.dumps({"bundle": {"createUpdaterArtifacts": False}}))
        cmd += ["--config", override]
    return cmd


def measure_tauri():
    base = WORK / "tauri"
    project = base / APP
    shutil.copytree(SOURCE, project, symlinks=True)
    instrument(project, tauri=True)
    env = tauri_env()
    install("default", project, env)
    subprocess.run([project / "node_modules/.bin/tauri", "--version"], cwd=project, env=env, check=True,
                   stdout=(RAW / "tauri-cli-version.txt").open("w"))
    lock = project / "src-tauri/Cargo.lock"
    before = lock.read_bytes()
    subprocess.run(["cargo", "fetch"], cwd=project / "src-tauri", env=env, check=True)
    record("default", "cargo-lock-unchanged", value=int(before == lock.read_bytes()))
    target = project / "src-tauri/target"

    def debug():
        ms = timed(tauri_cmd(project, "--debug", "--no-bundle"), project, env, log=RAW / "default-debug.log")
        record("default", "cold-debug-ms", value=ms)
        record("default", "debug-target", size=du(target))
    step("default", "cold-debug-ms", debug)
    shutil.rmtree(target, ignore_errors=True)

    release = tauri_cmd(project, "--bundles", "deb")
    ms = timed(release, project, env, log=RAW / "default-release.log")
    record("default", "cold-release-ms", value=ms)
    record("default", "release-target", size=du(target))
    record("default", "project", size=du(project, exclude=("node_modules", "target")))
    record("default", "global-tools", cargo=du(env["CARGO_HOME"]), rustup=du(env["RUSTUP_HOME"]),
           node=du(WORK / "node"))
    deb, = (target / "release/bundle/deb").glob("*.deb")
    exe = package_sizes("default", deb, base)
    step("default", "launch", launches, "default", exe, base / "default")
    step("default", "screenshot", screenshot, "default", exe, base / "default")
    step("default", "incremental-ms", series, "default", project, release, env)
    shutil.rmtree(target, ignore_errors=True)

    def optimized():
        opt = dict(env, CARGO_TARGET_DIR=str(base / "target-opt"), CARGO_PROFILE_RELEASE_OPT_LEVEL="z",
                   CARGO_PROFILE_RELEASE_LTO="true", CARGO_PROFILE_RELEASE_STRIP="true",
                   CARGO_PROFILE_RELEASE_PANIC="abort", CARGO_PROFILE_RELEASE_CODEGEN_UNITS="1")
        ms = timed(release, project, opt, log=RAW / "optimized-release.log")
        record("optimized", "cold-release-ms", value=ms)
        deb, = (base / "target-opt/release/bundle/deb").glob("*.deb")
        exe = package_sizes("optimized", deb, base / "optimized")
        launches("optimized", exe, base / "optimized")
    (base / "optimized").mkdir()
    if time.time() + 40 * 60 > DEADLINE:
        failure("optimized", "cold-release-ms", "time budget reached before the optimized build")
    else:
        step("optimized", "cold-release-ms", optimized)
    shutil.rmtree(base / "target-opt", ignore_errors=True)


def measure_tureen():
    base = WORK / "tureen"
    project = base / APP
    shutil.copytree(SOURCE, project, symlinks=True)
    subprocess.run(["bash", HERE / APP / "apply.sh", project, REPO], check=True)
    instrument(project, tauri=False)
    env = os.environ.copy()
    env["TUREEN_HOME"] = str(base / "store")
    install("tureen", project, env)
    cmd = [WORK / "bin/tureen", "build", "--project", project, "--origin", WORK / "origin",
           "--format", "deb", "--profile", "full", "--out", project / "release"]
    ms = timed(cmd, project, env, log=RAW / "tureen-build.log")
    record("tureen", "first-build-ms", value=ms)
    for name in ("release", "build"):
        shutil.rmtree(project / name)
    (project / "tureen.lock").unlink(missing_ok=True)
    ms = timed(cmd, project, env, log=RAW / "tureen-build.log")
    record("tureen", "cold-release-ms", value=ms)
    record("tureen", "project", size=du(project, exclude=("node_modules",)))
    record("tureen", "global-tools", store=du(env["TUREEN_HOME"]), cli=du(WORK / "bin/tureen"),
           node=du(WORK / "node"))
    deb, = (project / "release").glob("*.deb")
    exe = package_sizes("tureen", deb, base)
    step("tureen", "launch", launches, "tureen", exe, base / "tureen")
    step("tureen", "screenshot", screenshot, "tureen", exe, base / "tureen")
    step("tureen", "incremental-ms", series, "tureen", project, cmd, env)


for host in HOSTS:
    if host == "tureen" and not CONFIG["port"]:
        continue
    try:
        {"tauri": measure_tauri, "tureen": measure_tureen}[host]()
    except Exception as error:
        traceback.print_exc()
        failure("default" if host == "tauri" else "tureen", "host", error)
if (RAW / "failures.jsonl").exists():
    sys.exit("some steps failed; see failures.jsonl")
