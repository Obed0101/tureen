"""Linux integration contract. Run with a real dev runtime under Xvfb."""
import hashlib
from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

import gi

gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ci"))
from agent_task import Mcp


def main():
    binary, apps, artifacts = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    with tempfile.TemporaryDirectory(prefix="tureen-suite-") as temp:
        base = Path(temp)
        env = dict(os.environ, XDG_RUNTIME_DIR=temp, XDG_DATA_HOME=str(base/"data"),
                   XDG_CONFIG_HOME=str(base/"config"), XDG_CACHE_HOME=str(base/"cache"))

        def run(app, *argv, status=0):
            p = subprocess.run([binary, *argv, "--project", str(base / app), "--json"],
                               capture_output=True, text=True, timeout=120, env=env)
            if p.returncode != status:
                for directory in (base / app / ".tureen/evidence").glob("ev_*"):
                    shutil.copytree(directory, artifacts / "failure-evidence" / directory.name, dirs_exist_ok=True)
            assert p.returncode == status, (argv, p.returncode, p.stdout, p.stderr)
            return json.loads(p.stdout)

        for app in ("todo", "files", "desktop"):
            shutil.copytree(apps / app, base / app, ignore=shutil.ignore_patterns(".tureen"))
            result = run(app, "test")
            assert result["ok"] and len(result["tests"]) == 1
            print(app, result["tests"][0]["test"], "PASS", flush=True)

        assert run("todo", "test", "--list")["tests"][0]["test"] == "add a task"
        project = str(base / "todo")
        session = run("todo", "dev", "--detach", "--no-vite")["session"]
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                probe = subprocess.run([binary, "eval", "document.querySelector('#status')?.textContent",
                                        "--session", session, "--json"], env=env, capture_output=True,
                                       timeout=20, text=True)
                if probe.returncode == 0 and "0 left" in probe.stdout:
                    break
                time.sleep(0.05)
            else:
                raise AssertionError("normal dev session failed to render todo")
            bundle = run("todo", "evidence", "collect", "--session", session)
            assert bundle["verdict"] == "collected" and not bundle["missing"]
            trace = base/"todo"/bundle["path"]/"ipc.ndjson"
            assert any(json.loads(line)["op"] == "store.get" for line in trace.read_text().splitlines())
            run("todo", "session", "unlock", "--session", session)
            with closing(Mcp(binary, project, env=env)) as client:
                # Masking the screenshot interacts with the live window.
                client.tool("tureen_session_lock", session=session)
                try:
                    collected = client.tool("tureen_evidence_collect", session=session, project=project)
                finally:
                    client.tool("tureen_session_unlock", session=session)
                assert collected["verdict"] == "collected" and not collected["missing"]
        finally:
            run("todo", "session", "stop", "--session", session)
        with closing(Mcp(binary, project, env=env)) as client:
            saved = client.tool("tureen_evidence_get", project=project, id=collected["id"])
            assert saved["id"] == collected["id"] and saved["verdict"] == "collected"
            assert saved["manifest"]["sha256"]["ipc.ndjson"] and not saved["missing"]
            listed = client.tool("tureen_test_list", project=project)
            case, = listed["tests"]
            assert case == {"file": "items.test.js", "test": "add a task"}
            tested = client.tool("tureen_test_run", project=project, file=case["file"], name=case["test"])
            passed, = tested["tests"]
            assert tested["failed"] == 0 and passed["ok"] and passed["test"] == case["test"] and passed["file"] == case["file"], tested
        print("MCP stdio: evidence.collect live, evidence.get offline, test.list and test.run PASS", flush=True)
        isolated = base / "todo" / "tests" / "isolation.test.js"
        isolated.write_text('''import { test, expect } from "@tureen/test";
test("change native data", async ({app}) => {
  await app.call("store.set", {key:"fixture",value:17});
  if (await app.call("store.get", {key:"fixture"}) !== 17) throw Error("write failed");
});
test("new case starts empty", async ({app}) => {
  if (await app.call("store.get", {key:"fixture"}) !== null) throw Error("store leaked between cases");
});
''')
        assert len(run("todo", "test", "--file", isolated.name)["tests"]) == 2
        typed = base / "desktop" / "tests" / "heading.test.ts"
        typed.write_text('''import {test, expect} from "@tureen/test";
test("typed fixture", async ({app}) => {
  const heading: string = "Tureen desktop";
  await expect((await app.window("main")).getByRole("heading")).toHaveText(heading);
});
''')
        if shutil.which("tsc"):
            assert run("desktop", "test", "--file", typed.name)["ok"]
            print("typed fixture: PASS", flush=True)
        else:
            assert run("desktop", "test", "--file", typed.name, status=4)["error"]["code"] == "E_TOOLCHAIN"
            print("typed fixture: no compiler installed; missing-toolchain diagnostic passed", flush=True)
        recorded = run("todo", "record", "--file", "items.test.js")["tests"][0]["recording"]
        tape = base / "todo" / ".tureen" / "recordings" / (recorded + ".json")
        doc = json.loads(tape.read_text())
        assert "store.set" in [x["op"] for x in doc["ipc"]]
        assert [x["kind"] for x in doc["inputs"]] == ["fill", "click"]
        exported = base / "todo" / "tests" / "exported.test.js"
        exported.write_text(run("todo", "replay", recorded, "--export")["source"])
        assert run("todo", "test", "--file", exported.name)["ok"]
        assert run("todo", "replay", recorded, "--live")["ok"]
        states = set()
        for _ in range(10):
            result = run("todo", "replay", recorded)["tests"][0]
            assert result["calls"] == len(doc["ipc"]) and result["inputs"] == 2
            states.add(result["stateSha256"])
        assert len(states) == 1
        print("10 independent hermetic replays: identical DOM digest", *states, flush=True)
        doc["ipc"][0]["op"] = "wrong.operation"
        tape.write_text(json.dumps(doc))
        run("todo", "replay", recorded, status=10)
        doc["inputs"][0]["kind"] = "unknown"
        tape.write_text(json.dumps(doc))
        run("todo", "replay", recorded, status=3)
        run("todo", "replay", "../escape", status=2)

        bad = base / "todo" / "tests" / "failure.test.js"
        bad.write_text('''import { test, expect } from "@tureen/test";
test("missing button", async ({ app }) => {
  const w = await app.window("main");
  console.warn("fixture diagnostic");
  console.warn("Authorization: Bearer hidden-fixture");
  for (const [x, color] of [[4, "lime"], [60, "magenta"]]) {
    const el = document.createElement('span');
    if (x === 60) {el.dataset.tureenRedact=''; el.textContent='private-fixture';}
    Object.assign(el.style,{position:'fixed',left:x+'px',top:'4px',width:'40px',height:'40px',
                            backgroundColor:color,zIndex:'9999'});
    document.body.append(el);
  }
  console.warn("marked content: private-fixture");
  await w.getByRole("button",{name:"Missing"}).click();
});
''')
        result = run("todo", "test", "--file", bad.name, status=10)["tests"][0]
        directory = base / "todo" / result["evidence"]
        summary = run("todo", "evidence", "get", directory.name)
        shutil.copytree(directory, artifacts / "sample-evidence" / directory.name)
        assert summary["locator"]["name"] == "Missing" and summary["nearest"] and not summary["missing"]
        manifest = summary["manifest"]["sha256"]
        assert len(manifest) == 9
        for name, checksum in manifest.items():
            data = (directory / name).read_bytes()
            assert hashlib.sha256(data).hexdigest() == checksum
            assert b"private-fixture" not in data and b"hidden-fixture" not in data, name
        assert (directory / "screenshots/failure.png").read_bytes().startswith(b"\x89PNG\r\n\x1a\n")
        png = GdkPixbuf.Pixbuf.new_from_file(str(directory / "screenshots/failure.png"))
        def rgb(x, y):
            i = y * png.get_rowstride() + x * png.get_n_channels()
            return tuple(png.get_pixels()[i:i+3])
        assert rgb(20, 20) == (0, 255, 0), "visible control was not captured"
        assert rgb(80, 25) != (255, 0, 255), "private region visible"
        assert "fixture diagnostic" in (directory / "console.ndjson").read_text()
        assert json.loads((directory / "steps.ndjson").read_text())["ok"] is False
        (directory / "summary.json").write_text("{}")
        run("todo", "evidence", "get", directory.name, status=6)
        print("failure evidence, redaction, hashes, tamper and divergent replay: PASS")


if __name__ == "__main__":
    main()
