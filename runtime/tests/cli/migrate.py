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
    limited = {c["id"]: c for c in run("tauri", project)["manifest"]["capabilities"]}
    assert limited["limit"]["deny"] == ["window:close"] and limited["limit"]["permissions"] == [], limited
    assert "editor" in limited
    # A deny without a Tureen equivalent withholds every grant.
    acl.write_text('{"identifier":"limit","windows":["editor"],"permissions":["notes:deny-save"]}')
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
    shim = project / "tureen-shim"
    assert (shim / "core.ts").is_file() and (shim / "sdk/index.ts").is_file() and (shim / "vite.mjs").is_file()
    assert '"editor"' in (shim / "config.ts").read_text()
    assert '"@tureen/api"' not in (shim / "plugin-fs.ts").read_text()
    for row in preview["findings"]:
        if row["status"] != "mapped" and row["file"] != "":
            assert row.get("docs", "").startswith("https://"), row
    run("tauri", project, "--write", ok=False)
    odd = pathlib.Path(shutil.copytree(fixtures / "tauri", root / "odd"))
    conf = odd / "src-tauri/tauri.conf.json"
    data = json.loads(conf.read_text())
    data["app"]["windows"] = [{"label": "main window", "title": "", "width": 50, "height": 650.5}]
    conf.write_text(json.dumps(data))
    odd_result = run("tauri", odd)
    assert odd_result["manifest"]["windows"][0] == {"label": "main", "url": "/"}, odd_result["manifest"]["windows"]
    for item in ["window.title", "window.width", "window.height", "window.label: main window"]:
        assert item in odd_result["markdown"], item
    # A Vite + SvelteKit project: aliases instead of rewritten imports,
    # client-side routes, inline scripts and --check.
    kit = root / "kit"
    files = {
        "package.json": '{"name":"kit","devDependencies":{"vite":"^5","@sveltejs/kit":"^2"}}',
        "vite.config.ts": 'import { sveltekit } from "@sveltejs/kit/vite";\nimport { defineConfig } from "vite";\n\n'
                          'export default defineConfig({ plugins: [sveltekit()] });\n',
        "src/app.html": '<!doctype html>\n<html>\n<body>\n<script>\nwindow.boot = 1;\n</script>\n</body>\n</html>\n',
        "src/routes/+page.svelte": '<h1>Hi</h1>\n<script lang="ts">\nimport { invoke } from "@tauri-apps/api/core";\n'
                                   'import { getCurrentWindow } from "@tauri-apps/api/window";\n'
                                   'invoke("greet", { name: "x" });\n</script>\n',
        "src-tauri/Cargo.toml": '[package]\nname = "kit"\n\n[dependencies]\ntauri = "2"\n',
        "src-tauri/build.rs": "fn main() { tauri_build::build() }\n",
        "src-tauri/src/lib.rs": "#[tauri::command]\nfn greet(name: String) -> String { name }\n",
        "src-tauri/tauri.conf.json": json.dumps({
            "identifier": "org.example.kit", "productName": "Kit", "version": "1.0.0",
            "build": {"frontendDist": "../build", "devUrl": "http://localhost:5173",
                      "beforeBuildCommand": "npm run build"},
            "app": {"windows": [{"label": "main", "title": "Kit", "decorations": False},
                                {"label": "settings", "url": "/settings"}],
                    "security": {"csp": None}}}),
        "src-tauri/capabilities/default.json": json.dumps({
            "identifier": "default", "windows": ["main", "settings"],
            "permissions": ["core:default", "fs:deny-write-text-file", "fs:allow-read-text-file"]}),
    }
    for name, text in files.items():
        (kit / name).parent.mkdir(parents=True, exist_ok=True)
        (kit / name).write_text(text)
    migrated = run("tauri", kit, "--write")
    m = migrated["manifest"]
    assert m["frontend"] == {"root": ".", "devServer": "vite", "dist": "build",
                             "buildCommand": "npm run build && node tureen-shim/postbuild.mjs build --route /settings/"}, m
    assert [w["url"] for w in m["windows"]] == ["/", "/settings/"], m["windows"]
    cap = m["capabilities"][0]
    assert cap["deny"] == ["fs:write"] and "fs:read" in cap["permissions"] and "event:emit" in cap["permissions"], cap
    vite = (kit / "vite.config.ts").read_text()
    assert vite.startswith('import { withTureenShim } from "./tureen-shim/vite.mjs";\n'), vite
    assert "export default withTureenShim(defineConfig({ plugins: [sveltekit()] }));" in vite, vite
    assert (kit / "src/routes/+page.svelte").read_text() == files["src/routes/+page.svelte"]
    found = {(r["file"], r["item"]): r for r in migrated["findings"]}
    assert found[("src/routes/+page.svelte", "invoke greet")]["line"] == 5
    assert found[("src/routes/+page.svelte", "@tauri-apps/api/window getCurrentWindow")]["status"] == "partial"
    assert found[("src/app.html", "inline <script>")]["line"] == 4
    assert found[("src-tauri/tauri.conf.json", "window.decorations")]["status"] == "not-implemented"
    assert found[("src-tauri/tauri.conf.json", "app.security.csp")]["docs"].endswith("#inline-scripts-and-csp")
    assert ("package.json", 'client-side router "@sveltejs/kit"') in found
    assert "Suggested issue" in found[("src-tauri/tauri.conf.json", "window.decorations")]["action"]
    commands = (kit / "tureen-shim/commands.ts").read_text()
    assert "export interface GreetArgs {\n  name: string;\n}" in commands, commands

    def check(directory):
        proc = subprocess.run([sys.argv[1], "migrate", "--json", "--from", "tauri", directory, "--check"],
                              capture_output=True, text=True)
        return proc.returncode, json.loads(proc.stdout)

    code, checked = check(kit)
    assert code == 1 and [p["item"] for p in checked["pending"]] == ["command greet"], checked
    ported = "\n".join(line if "notPorted(\"greet\"" not in line else '  greet: async (args) => `Hello ${args.name}`,'
                       for line in commands.split("\n"))
    (kit / "tureen-shim/commands.ts").write_text(ported)
    code, checked = check(kit)
    assert code == 0 and checked["ok"], checked
    (kit / "vite.config.ts").write_text(files["vite.config.ts"])
    code, checked = check(kit)
    assert code == 1 and checked["pending"][0]["item"] == "Vite aliases", checked

    electron = pathlib.Path(shutil.copytree(fixtures / "electron", root / "electron"))
    result = run("electron", electron, "--write")
    assert result["manifest"]["windows"] == [{"label":"main","title":"Notes","width":810,"height":640}]
    for item in ["No direct equivalent", "contextBridge.exposeInMainWorld notes", "ipcMain.handle save-note",
                 "notes.save", "BrowserWindow.webPreferences"]:
        assert item in result["markdown"]
    (electron / "package.json").write_text("{")
    run("electron", electron, ok=False)

    # Regressions found by benchmarks/real-apps/migrate-e2e.sh: windows
    # hidden at start, Windows-only build steps, a type name declared in two
    # modules, chrono dates and the link of a command that is not ported.
    hidden = root / "hidden"
    files = {
        "package.json": '{"name":"hidden","devDependencies":{"vite":"^5"}}',
        "src-tauri/Cargo.toml": '[package]\nname = "hidden"\n\n[dependencies]\ntauri = "2"\nchrono = "0.4"\n',
        "src-tauri/src/lib.rs": "mod preferences;\nmod sampling;\n"
                                "#[tauri::command]\nfn snap(at: chrono::DateTime<chrono::Utc>) -> "
                                "Result<crate::sampling::Snapshot, String> { todo!() }\n"
                                "#[tauri::command]\nfn prefs() -> preferences::Snapshot { todo!() }\n",
        "src-tauri/src/sampling.rs": "#[derive(serde::Serialize)]\npub struct Snapshot { pub cpu: f64 }\n",
        "src-tauri/src/preferences/mod.rs": "#[derive(serde::Serialize)]\npub struct Snapshot { pub theme: String }\n",
        "src-tauri/tauri.conf.json": json.dumps({
            "identifier": "org.example.hidden", "productName": "Hidden", "version": "1.0.0",
            "build": {"frontendDist": "../dist",
                      "beforeBuildCommand": "taskkill /f /im hidden.exe 2>nul & npm run build"},
            "app": {"windows": [{"label": "main", "title": "Main", "visible": False},
                                {"label": "settings", "title": "Settings", "url": "/?view=settings",
                                 "width": 640, "height": 480, "visible": False}]}}),
    }
    for name, text in files.items():
        (hidden / name).parent.mkdir(parents=True, exist_ok=True)
        (hidden / name).write_text(text)
    migrated = run("tauri", hidden, "--write")
    m = migrated["manifest"]
    # Both windows are in tureen.json; the first one opens visible (Rust setup
    # code that showed it is not ported), the other hidden for window.show.
    assert [(w["label"], w.get("visible")) for w in m["windows"]] == [("main", None), ("settings", False)], m["windows"]
    config = (hidden / "tureen-shim/config.ts").read_text()
    assert '"settings"' in config and "hidden" not in config and "/?view=settings" in config, config
    rows = [r for r in migrated["findings"] if r["item"].startswith("window.visible")]
    assert len(rows) == 2 and all(r["docs"].endswith("#hidden-windows") for r in rows), rows
    assert sorted(r["status"] for r in rows) == ["mapped", "partial"], rows
    shim = (hidden / "tureen-shim/window.ts").read_text()
    assert "win.show({ label: this.label })" in shim and "win.hide({ label: this.label })" in shim, shim
    assert "taskkill" not in m["frontend"]["buildCommand"], m["frontend"]
    assert m["frontend"]["buildCommand"].startswith("npm run build"), m["frontend"]
    assert any("Windows-only" in r["item"] + r.get("action", "") for r in migrated["findings"]), migrated["findings"]
    commands = (hidden / "tureen-shim/commands.ts").read_text()
    assert "export interface SnapArgs {\n  at: string;\n}" in commands, commands
    assert 'to tureen-shim/commands.ts`, "commands"));' in commands, commands
    report = run("tauri", hidden, "--report")
    results = {c["name"]: c["result"] for c in report["commands"]}
    assert results["snap"]["properties"] == {"cpu": {"type": "number"}}, results["snap"]
    assert results["prefs"]["properties"] == {"theme": {"type": "string"}}, results["prefs"]
