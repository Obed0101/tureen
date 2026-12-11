"""Migrate pinned Tauri apps with `tureen migrate --write` and run them.

Usage: migrate_e2e.py <tureen> <config.json> <workdir> <outdir> [app ...]

Run from migrate-e2e.sh under Xvfb and a D-Bus session, with node on PATH
and TUREEN_DEV_RUNTIME set. For each app of <config.json> (repository and
commit come from migrate-corpus.json) the script:

1. fetches the app at its pinned commit;
2. runs `tureen migrate --from tauri <app> --write`;
3. copies the files of migrate-e2e/<app>/ over the project, points the
   `ported` entries of tureen-shim/commands.ts at the hand-ported handlers of
   tureen-shim/ported.ts (written following the guide and the skill) and
   adds the `grant` permissions and scopes to a capability of tureen.json;
4. installs the dependencies and runs `frontend.buildCommand` of tureen.json;
5. starts `tureen dev --detach`, waits until the accessibility tree has the
   expected text, takes a screenshot, clicks the listed elements and checks
   the text each click must show (in the window `window` when given; with
   `key`, the element gets that key press instead of a click; with `eval`,
   the JavaScript expression `js` evaluated in that window must contain every
   string of `contains`);
6. fails on any console error, then runs `tureen migrate --check`.

Each step is written to <outdir>/<app>/steps.jsonl. The exit status is
non-zero when any app fails. Set E2E_KEEP_GOING=1 to run every step even
after a failure (to collect evidence).
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time
from html.parser import HTMLParser
from pathlib import Path

HERE = Path(__file__).resolve().parent
KEEP_GOING = os.environ.get("E2E_KEEP_GOING") == "1"


class Failed(Exception):
    pass


class InlineScripts(HTMLParser):
    """Counts <script> elements without src that have a body: the Tureen CSP
    blocks them, so postbuild.mjs must have moved them to files."""

    def __init__(self):
        super().__init__()
        self.found, self.open = 0, False

    def handle_starttag(self, tag, attrs):
        self.open = tag == "script" and not any(name == "src" for name, _ in attrs)

    def handle_endtag(self, tag):
        self.open = False

    def handle_data(self, data):
        if self.open and data.strip():
            self.found += 1
            self.open = False

    @classmethod
    def count(cls, text):
        parser = cls()
        parser.feed(text)
        parser.close()
        return parser.found


class App:
    def __init__(self, tureen, name, spec, conf, work, out):
        self.tureen, self.name, self.spec, self.conf = tureen, name, spec, conf
        self.src = work / name
        self.out = out / name
        self.out.mkdir(parents=True, exist_ok=True)
        self.session = self.last_session = None
        self.failures = []

    def step(self, name, ok=True, **info):
        line = {"step": name, "ok": ok, **info}
        with (self.out / "steps.jsonl").open("a") as f:
            print(json.dumps(line), file=f)
        print(f"[{self.name}] {'ok  ' if ok else 'FAIL'} {name} {json.dumps(info)[:600]}", flush=True)
        if not ok:
            self.failures.append(name)
            if not KEEP_GOING:
                raise Failed(name)

    def run(self, cmd, log, timeout=900, env=None, check=True):
        with (self.out / log).open("ab") as f:
            f.write(f"$ {' '.join(map(str, cmd))}\n".encode())
            f.flush()
            p = subprocess.run(list(map(str, cmd)), cwd=self.src, stdout=f, stderr=subprocess.STDOUT,
                               timeout=timeout, env=env)
        if check and p.returncode != 0:
            tail = (self.out / log).read_text(errors="replace")[-1500:]
            raise subprocess.CalledProcessError(p.returncode, cmd, output=tail)
        return p.returncode

    def tureen_json(self, *args, session=True, timeout=120):
        cmd = [self.tureen, *args, "--json"]
        if session and self.session:
            cmd += ["--session", self.session]
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, cwd=self.src)
        try:
            doc = json.loads(p.stdout.splitlines()[0]) if p.stdout.strip() else {}
        except json.JSONDecodeError:
            doc = {"raw": p.stdout[-2000:]}
        return p.returncode, doc, p.stderr

    # 1. Source at the pinned commit.
    def fetch(self):
        shutil.rmtree(self.src, ignore_errors=True)
        subprocess.run(["git", "init", "-q", self.src], check=True)
        subprocess.run(["git", "-C", self.src, "fetch", "-q", "--depth", "1", self.spec["repo"], self.spec["commit"]],
                       check=True)
        subprocess.run(["git", "-C", self.src, "checkout", "-q", "FETCH_HEAD"], check=True)
        self.step("fetch", commit=self.spec["commit"])

    # 2. The migration, exactly as the guide says.
    def migrate(self):
        code, doc, err = self.tureen_json("migrate", "--from", "tauri", str(self.src), "--write", session=False)
        (self.out / "migrate-write.json").write_text(json.dumps(doc, indent=1))
        self.step("migrate --write", ok=code == 0 and (self.src / "tureen-shim").is_dir(), exit=code,
                  stderr=err[-600:])
        for name in ("tureen.json", "migration-report.md", "tureen-shim/commands.ts"):
            if (self.src / name).is_file():
                shutil.copy(self.src / name, self.out / name.replace("/", "-"))
        diff = subprocess.run(["git", "-C", self.src, "diff"], capture_output=True, text=True).stdout
        (self.out / "source.diff").write_text(diff)

    # 3. Commands ported by hand.
    def overlay(self):
        port = HERE / "migrate-e2e" / self.name
        files = [p for p in port.rglob("*") if p.is_file()] if port.is_dir() else []
        for p in files:
            dest = self.src / p.relative_to(port)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(p, dest)
        commands = self.src / "tureen-shim" / "commands.ts"
        text = commands.read_text()
        names = self.conf.get("ported", [])
        if names:
            text = re.sub(r'(import type \{ Handler \} from "\./internal\.js";\n)',
                          r'\1import { ported } from "./ported.js";\n', text, count=1)
        missing = []
        for name in names:
            text, n = re.subn(rf'"{re.escape(name)}": \(args\) => notPorted\([^\n]*\),\n',
                              f'"{name}": ported["{name}"],\n', text)
            if n != 1:
                missing.append(name)
        commands.write_text(text)
        grant = self.conf.get("grant")
        if grant:
            manifest = json.loads((self.src / "tureen.json").read_text())
            cap = next(c for c in manifest["capabilities"] if c["id"] == grant.get("capability", "default"))
            cap["permissions"] += [p for p in grant.get("permissions", []) if p not in cap["permissions"]]
            for module, allow in grant.get("scopes", {}).items():
                scope = cap.setdefault("scopes", {}).setdefault(module, {}).setdefault("allow", [])
                scope += [a for a in allow if a not in scope]
            (self.src / "tureen.json").write_text(json.dumps(manifest, indent=2) + "\n")
        shutil.copy(commands, self.out / "tureen-shim-commands.ported.ts")
        self.step("ported files", ok=not missing, files=[str(p.relative_to(port)) for p in files], ported=names,
                  missing=missing, grant=grant)

    # 4. Install and build.
    def build(self):
        if (self.src / "pnpm-lock.yaml").is_file():
            install = ["pnpm", "install", "--frozen-lockfile"]
        elif (self.src / "package-lock.json").is_file():
            install = ["npm", "ci"]
        else:
            install = ["npm", "install"]
        try:
            self.run(install, "install.log")
            self.step("install", cmd=" ".join(install))
        except subprocess.CalledProcessError as e:
            self.step("install", ok=False, cmd=" ".join(install), tail=e.output)
        manifest = json.loads((self.src / "tureen.json").read_text())
        command = manifest.get("frontend", {}).get("buildCommand", "")
        if not command:
            self.step("build", ok=False, error="tureen.json has no frontend.buildCommand")
            return
        try:
            self.run(["sh", "-c", command], "build.log")
            dist = self.src / manifest["frontend"].get("dist", "dist")
            inline = [str(p.relative_to(dist)) for p in dist.rglob("*.html")
                      if InlineScripts.count(p.read_text(errors="replace"))]
            self.step("build", ok=(dist / "index.html").is_file() and not inline, command=command,
                      inline_scripts=inline)
        except subprocess.CalledProcessError as e:
            self.step("build", ok=False, command=command, tail=e.output)

    # 5. Run with the dev runtime and look at the first page.
    def snapshot_until(self, text, timeout_s=60, window=None, seen=None):
        """Poll the accessibility tree until it contains `text`. Lines that
        appear on the way (a toast, an error) are added to `seen`."""
        deadline = time.monotonic() + timeout_s
        last = {}
        while time.monotonic() < deadline:
            code, doc, _ = self.tureen_json("snapshot", *(["--window", window] if window else []))
            if code != 0 or "tree" not in doc:
                last = {"error": doc.get("error", doc)}
            else:
                last = doc
                if seen is not None:
                    seen.update(re.sub(r" \[ref=e\d+\]", "", line).strip() for line in doc["tree"].splitlines())
                if text in doc["tree"]:
                    return doc, True
            time.sleep(0.5)
        return last, False

    def console(self, since=0):
        _, doc, _ = self.tureen_json("logs", "--since", str(since), "--limit", "500")
        return doc.get("entries", []), doc.get("cursor", since)

    def run_dev(self):
        code, doc, err = self.tureen_json("dev", "--detach", "--project", str(self.src), session=False, timeout=180)
        self.session = self.last_session = doc.get("session")
        self.step("tureen dev", ok=code == 0 and bool(self.session), mode=doc.get("mode"), error=doc.get("error"),
                  stderr=err[-600:])
        if not self.session:
            return
        expect = self.conf["expect"]
        snap, found = self.snapshot_until(expect)
        (self.out / "snapshot.txt").write_text(snap.get("tree", json.dumps(snap)))
        self.tureen_json("screenshot", "--out", str(self.out / "first-page.png"))
        entries, cursor = self.console()
        self.save_logs(entries, "logs-first-page.jsonl")
        errors = self.errors(entries)
        self.step("first page", ok=found, expect=expect)
        self.step("no console errors on the first page", ok=not errors, errors=errors[:10])
        for i, click in enumerate(self.conf.get("clicks", []), 1):
            snap, _ = self.snapshot_until(click["name"], 20)
            m = re.search(rf'- {click["role"]} "{re.escape(click["name"])}[^"\n]*"[^\n]*\[ref=(e\d+)\]', snap.get("tree", ""))
            if not m:
                self.step(f"click {i}", ok=False, error=f'no {click["role"]} "{click["name"]}"')
                continue
            before = {re.sub(r" \[ref=e\d+\]", "", line).strip() for line in snap["tree"].splitlines()}
            if click.get("key"):  # menus that open on keydown or pointer gestures
                code, doc, err = self.tureen_json("act", "press", m.group(1), "--key", click["key"], "--gen",
                                                  str(snap["gen"]))
            else:
                code, doc, err = self.tureen_json("act", "click", m.group(1), "--gen", str(snap["gen"]))
            window = click.get("window")
            seen = set()
            after, found = self.snapshot_until(click["expect"], 20, window, seen)
            (self.out / f"snapshot-click{i}.txt").write_text(after.get("tree", ""))
            self.tureen_json("screenshot", "--out", str(self.out / f"click{i}.png"),
                             *(["--window", window] if window else []))
            entries, cursor = self.console(cursor)
            self.save_logs(entries, f"logs-click{i}.jsonl")
            errors = self.errors(entries)
            if window:  # what the window that was clicked shows now
                self.snapshot_until("\0", 0.1, None, seen)
            new = sorted(seen - before)[:20]
            evaluated, eval_ok = None, True
            if click.get("eval"):
                _, edoc, _ = self.tureen_json("eval", click["eval"]["js"], *(["--window", window] if window else []))
                evaluated = edoc.get("result", edoc)
                eval_ok = all(s in str(evaluated) for s in click["eval"]["contains"])
            self.step(f"click {i}", ok=code == 0 and found and not errors and eval_ok, target=click, errors=errors[:10],
                      act=doc if code else None, new_lines=new, snapshot_error=after.get("error"), evaluated=evaluated)

    def errors(self, entries):
        allowed = [re.compile(p) for p in self.conf.get("allowErrors", [])]
        return [e.get("message", "")[:400] for e in entries
                if e.get("level") == "error" and not any(p.search(e.get("message", "")) for p in allowed)]

    def save_logs(self, entries, name):
        with (self.out / name).open("w") as f:
            for e in entries:
                print(json.dumps(e), file=f)

    def stop(self):
        if self.session:
            code, _, _ = self.tureen_json("session", "stop")
            self.session = None
            self.step("session stop", ok=code == 0)

    # 6. What the check still lists.
    def check(self):
        _, doc, _ = self.tureen_json("migrate", "--from", "tauri", str(self.src), "--check", session=False)
        (self.out / "check.json").write_text(json.dumps(doc, indent=1))
        self.step("migrate --check", pending=len(doc.get("pending", [])),
                  not_implemented=len(doc.get("notImplemented", [])))


def main(tureen, config, workdir, outdir, *only):
    conf = json.loads(Path(config).read_text())
    corpus = json.loads((HERE / "migrate-corpus.json").read_text())
    work, out = Path(workdir), Path(outdir)
    work.mkdir(parents=True, exist_ok=True)
    results = {}
    for name, spec in conf.items():
        if only and name not in only:
            continue
        app = App(os.path.abspath(tureen), name, corpus[name], spec, work, out)
        try:
            app.fetch()
            app.migrate()
            app.overlay()
            app.build()
            app.run_dev()
        except Failed:
            pass
        except Exception as e:  # an unexpected error is a failure, not a crash of the whole run
            app.failures.append(f"{type(e).__name__}: {str(e)[:400]}")
            print(f"[{name}] FAIL {type(e).__name__}: {e}", flush=True)
        finally:
            try:
                app.stop()
            except Failed:
                pass
            if app.last_session:
                for log in Path(os.environ.get("XDG_RUNTIME_DIR", "/tmp")).glob(f"tureen*/{app.last_session}.log"):
                    shutil.copy(log, app.out / "session.log")
        try:
            app.check()
        except Failed:
            pass
        results[name] = {"ok": not app.failures, "failed": app.failures}
    (out / "summary.json").write_text(json.dumps(results, indent=1))
    print(json.dumps(results, indent=1))
    return 0 if results and all(r["ok"] for r in results.values()) else 1


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:]))
