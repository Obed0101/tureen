"""End-to-end migration checks against synthetic projects; never execute their scripts."""
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

fixtures = pathlib.Path(__file__).parent / "migration"


def run(kind, directory, *flags, ok=True):
    proc = subprocess.run([sys.argv[1], "migrate", "--json", "--from", kind,
                           directory, *flags], capture_output=True, text=True)
    assert (proc.returncode == 0) == ok, (proc.returncode, proc.stdout, proc.stderr)
    return json.loads(proc.stdout)


with tempfile.TemporaryDirectory() as tmp:
    root = pathlib.Path(tmp)
    project = pathlib.Path(shutil.copytree(fixtures / "tauri", root / "tauri"))
    src = project / "app.ts"
    before = src.read_text()
    preview = run("tauri", project)
    assert not (project / "tureen.json").exists() and src.read_text() == before
    assert "+++ b/app.ts" in preview["diff"] and "save_note" in preview["markdown"]
    assert "@tauri-apps/plugin-dialog" in preview["markdown"]
    manifest = preview["manifest"]
    assert manifest["windows"][0]["url"] == "/editor.html"
    assert manifest["frontend"]["dist"] == "dist"
    scope = manifest["capabilities"][0]["scopes"]
    assert scope == {"window": {"allow": ["editor"]}, "shell": {"allow": ["https://example.org/docs"]}}
    uncertain = project / "mixed.ts"
    uncertain.write_text("import { invoke as backend, Channel } from '@tauri-apps/api/core';\n"
                         "backend<string>(name);\n"
                         "const template = `\nimport { invoke } from '@tauri-apps/api/core';\n`;\n")
    original = uncertain.read_text()
    extra = run("tauri", project)
    assert "invoke (dynamic)" in extra["markdown"] and "mixed.ts" not in extra["diff"]
    assert uncertain.read_text() == original
    uncertain.unlink()
    acl = project / "src-tauri/capabilities/limit.json"
    acl.write_text('{"identifier":"limit","windows":["editor"],"permissions":["core:window:deny-close"]}')
    assert not run("tauri", project)["manifest"]["capabilities"]
    acl.unlink()
    marker = project / "migration-report.md"
    marker.symlink_to(root / "outside")
    run("tauri", project, "--write", ok=False)
    assert src.read_text() == before and not (root / "outside").exists()
    marker.unlink()
    run("tauri", project, "--write")
    assert json.loads((project / "tureen.json").read_text()) == manifest
    assert json.loads((project / "migration-report.json").read_text())["findings"] == preview["findings"]
    assert marker.read_text() == preview["markdown"]
    assert src.read_text().count('"@tureen/api"') == 2
    assert before.split("const sample")[1] == src.read_text().split("const sample")[1]
    run("tauri", project, "--write", ok=False)
    odd = pathlib.Path(shutil.copytree(fixtures / "tauri", root / "odd"))
    conf = odd / "src-tauri/tauri.conf.json"
    data = json.loads(conf.read_text())
    data["app"]["windows"] = [{"label": "main window", "title": "", "width": 50, "height": 650.5}]
    conf.write_text(json.dumps(data))
    odd_result = run("tauri", odd)
    assert odd_result["manifest"]["windows"][0] == {"label": "main"}, odd_result["manifest"]["windows"]
    for item in ["window.title", "window.width", "window.height", "window.label: main window"]:
        assert item in odd_result["markdown"], item
    electron = pathlib.Path(shutil.copytree(fixtures / "electron", root / "electron"))
    result = run("electron", electron, "--write")
    assert result["manifest"]["windows"] == [{"label":"main","title":"Notes","width":810,"height":640}]
    for item in ["No direct equivalent", "contextBridge.exposeInMainWorld notes", "ipcMain.handle save-note",
                 "notes.save", "BrowserWindow.webPreferences"]:
        assert item in result["markdown"]
    (electron / "package.json").write_text("{")
    run("electron", electron, ok=False)
