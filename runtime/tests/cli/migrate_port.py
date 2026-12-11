"""`tureen migrate --report` and `--stubs` against a synthetic Tauri project.

Usage: migrate_port.py <tureen> <tureen-opgen> <repo-root> <c++ compiler>

Never executes project code. The generated operation definitions are checked
with tureen-opgen and the generated C++ handlers with -fsyntax-only.
"""
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

tureen, opgen, repo, cxx = sys.argv[1:5]
repo = pathlib.Path(repo)
fixture = pathlib.Path(__file__).parent / "migration" / "tauri-port"


def run(*args, ok=True):
    proc = subprocess.run([tureen, "migrate", "--json", "--from", "tauri", *args],
                          capture_output=True, text=True)
    assert (proc.returncode == 0) == ok, (args, proc.returncode, proc.stdout, proc.stderr)
    return json.loads(proc.stdout)


def by(rows, key, value):
    found = [r for r in rows if r.get(key) == value]
    assert found, (key, value, rows)
    return found[0]


with tempfile.TemporaryDirectory() as tmp:
    root = pathlib.Path(tmp)
    project = pathlib.Path(shutil.copytree(fixture, root / "app"))
    files = {p: p.read_bytes() for p in project.rglob("*") if p.is_file()}

    # ---- report ---------------------------------------------------------------------------
    rep = run(str(project), "--report")
    assert rep["ok"] and rep["module"] == "notesport", rep["module"]
    names = sorted(c["name"] for c in rep["commands"])
    # Comments and raw strings hide commands; generate_handler! names a missing one.
    assert names == ["export_bytes", "list_notes", "removed_command", "save_note", "search_notes", "type"], names
    save = by(rep["commands"], "name", "save_note")
    assert save["op"] == "notesport.saveNote" and save["line"] == 16 and not save["async"]
    params = {p["name"]: p for p in save["params"]}
    assert params["state"]["injected"] == "State" and params["body"]["js"] == "body"
    assert save["result"] == {"type": "integer"}
    search = by(rep["commands"], "name", "search_notes")
    assert [p["js"] for p in search["params"]] == ["query_text", "max_results"]
    assert search["result"]["type"] == "array"
    assert by(rep["commands"], "name", "export_bytes")["result"] == {"type": "bytes"}
    kind = by(rep["commands"], "name", "type")
    assert kind["async"] and kind["op"] == "notesport.type" and "Channel" in kind["note"]
    assert "not found" in by(rep["commands"], "name", "removed_command")["note"]

    plugins = {p["name"]: p for p in rep["plugins"]}
    assert set(plugins) == {"dialog", "fs", "sql", "store", "global-shortcut"}, set(plugins)
    assert plugins["dialog"]["status"] == "partial" and plugins["dialog"]["tureen"] == "dialog"
    assert sorted(plugins["fs"]["sources"]) == ["Cargo.toml", "frontend", "rust"]
    assert plugins["sql"]["status"] == "not-implemented"

    invokes = {i["command"]: i for i in rep["invokes"]}
    assert invokes["save_note"]["status"] == "mapped" and invokes["save_note"]["tureen"] == "tureen-shim/commands.ts"
    assert "notesport.saveNote" in invokes["save_note"]["note"]
    assert invokes["not_a_command"]["status"] == "manual"

    events = [(e["side"], e["name"], e["status"]) for e in rep["events"]]
    assert ("rust", "notes/listed", "manual") in events and ("rust", "notes-changed", "manual") in events
    assert ("frontend", "notes/listed", "mapped") in events  # the shim renames it to notes.listed
    assert ("frontend", "ready", "mapped") in events and ("rust", "ready", "manual") in events
    assert "notes.listed" in by(rep["events"], "name", "notes/listed")["note"]

    caps = {c["permission"]: c for c in rep["capabilities"]}
    assert caps["dialog:allow-open"]["status"] == "mapped"
    assert caps["fs:allow-appdata-read-recursive"]["tureen"] == "fs:read"
    assert caps["fs:allow-write-text-file"]["tureen"] == "fs:write"
    assert caps["sql:default"]["status"] == "not-implemented"
    assert caps["notes-port:allow-save"]["status"] == "manual"
    suggested = rep["suggested"]
    for perm in ("dialog:open", "fs:read", "fs:write", "store:read", "store:write", "event:emit"):
        assert perm in suggested["permissions"], (perm, suggested)
    assert suggested["scopes"]["fs"]["allow"] == ["$APPDATA/**", "$APPDATA/notes/**"], suggested["scopes"]
    assert suggested["scopes"]["fs"]["deny"] == ["$APPDATA/notes/secret"]

    frontend = {(f["module"], f["name"]): f for f in rep["frontend"]}
    assert frontend[("@tauri-apps/api/event", "listen")]["status"] == "mapped"
    assert frontend[("@tauri-apps/plugin-dialog", "open")]["status"] == "mapped"
    assert frontend[("@tauri-apps/plugin-dialog", "open")]["tureen"] == "tureen-shim/plugin-dialog.ts"
    native = {n["name"]: n["status"] for n in rep["native"]}
    assert native["register_uri_scheme_protocol"] == "not-implemented" and native["manage"] == "manual"
    assert native["fs::read_to_string"] == "partial"

    gaps = {g["item"] for g in rep["gaps"]}
    assert {"plugin sql", "plugin global-shortcut", "permission sql:default", "register_uri_scheme_protocol"} <= gaps, gaps
    sections = ("commands", "invokes", "events", "plugins", "capabilities", "frontend", "native", "project")
    for key in sections:
        for row in rep[key]:
            assert row["docs"].startswith("https://") and "file" in row and "line" in row, (key, row)
            assert row["status"] != "not-implemented" or row["issue"], row
    total = sum(rep["summary"].values())
    rows = sum(len(rep[k]) for k in sections)
    assert total == rows, (total, rows)

    human = subprocess.run([tureen, "migrate", "--from", "tauri", str(project), "--report"],
                           capture_output=True, text=True, check=True).stdout
    assert "## Commands" in human and "notesport.saveNote" in human and "migrating.md#commands" in human

    # ---- usage errors ---------------------------------------------------------------------
    for bad in (["--report", "--write"], ["--report", "--stubs"], ["--stubs", "--module", "fs"],
                ["--stubs", "--module", "Bad"], ["--module", "notes"]):
        err = run(str(project), *bad, ok=False)
        assert err["error"]["code"] == "E_USAGE", (bad, err)
    err = subprocess.run([tureen, "migrate", "--json", "--from", "electron", str(project), "--report"],
                         capture_output=True, text=True)
    assert json.loads(err.stdout)["error"]["code"] == "E_USAGE"
    assert {p: p.read_bytes() for p in project.rglob("*") if p.is_file()} == files, "report or usage wrote files"

    # ---- stubs preview, then write --------------------------------------------------------
    preview = run(str(project), "--stubs", "--module", "notes")
    assert "+++ b/tureen-port/ops/notes.json" in preview["diff"]
    assert not (project / "tureen-port").exists()
    run(str(project), "--stubs", "--write")
    main = (project / "src/main.ts").read_text()
    assert 'invoke<number>("notesport.saveNote", { title, body })' in main, main
    assert 'invoke("notesport.listNotes", { limit: 10 })' in main
    assert 'invoke("not_a_command")' in main
    assert 'import { listen as tureenListen, event as tureenEvent } from "@tureen/api";' in main, main
    assert 'from "@tauri-apps/plugin-dialog"' in main  # no safe mapping: left for review
    assert main.count('"@tureen/api"') == 2

    defs = json.loads((project / "tureen-port/ops/notesport.json").read_text())
    ops = {o["op"]: o for o in defs["ops"]}
    assert set(ops) == {"notesport.saveNote", "notesport.listNotes", "notesport.searchNotes",
                        "notesport.exportBytes", "notesport.type"}, set(ops)
    save = ops["notesport.saveNote"]
    assert save["params"]["required"] == ["title", "body"] and "pinned" in save["params"]["properties"]
    assert "state" not in save["params"]["properties"] and "blocking" not in save
    assert ops["notesport.listNotes"]["blocking"] is True
    assert "onProgress" not in ops["notesport.type"]["params"]["properties"]
    cpp = (project / "tureen-port/native/notesport_ops.cpp").read_text()
    assert cpp.count("rt.register_op(") == 5 and cpp.count("code::kUnsupported") == 5
    ts = (project / "tureen-port/src/notesport.ts").read_text()
    assert "export function saveNote(params: SaveNoteParams" in ts and "pinned?: boolean;" in ts
    assert "export function exportBytes(params: ExportBytesParams = {}" in ts

    commands = (project / "tureen-shim/commands.ts").read_text()
    assert '"save_note": "notesport.saveNote",' in commands and "export interface SaveNoteArgs" in commands, commands

    # --check: every command is served by a native operation; the dialog
    # import has no alias without a Vite config.
    proc = subprocess.run([tureen, "migrate", "--json", "--from", "tauri", str(project), "--check"],
                          capture_output=True, text=True)
    checked = json.loads(proc.stdout)
    assert proc.returncode == 1 and not checked["ok"], checked
    assert not [p for p in checked["pending"] if p["item"].startswith("command ")], checked

    # A second run refuses to overwrite the generated tree.
    assert run(str(project), "--stubs", "--write", ok=False)["error"]["code"] == "E_MIGRATE"

    # ---- generated definitions pass opgen; generated C++ compiles --------------------------
    gen = root / "gen"
    shutil.copytree(repo / "runtime/ops", gen / "runtime/ops")
    shutil.copy(project / "tureen-port/ops/notesport.json", gen / "runtime/ops/notesport.json")
    (gen / "runtime/src/generated").mkdir(parents=True)
    (gen / "sdk/api/src").mkdir(parents=True)
    (gen / "docs/reference").mkdir(parents=True)
    proc = subprocess.run([opgen, str(gen)], capture_output=True, text=True)
    assert proc.returncode == 0, proc.stderr
    assert "notesport.saveNote" in (gen / "runtime/src/generated/ops.cpp").read_text()
    proc = subprocess.run([cxx, "-std=c++17", "-fsyntax-only", "-Wall", "-Wextra", "-Werror",
                           "-I", str(repo / "runtime/include"), "-I", str(repo / "runtime/src/core"),
                           str(project / "tureen-port/native/notesport_ops.cpp")], capture_output=True, text=True)
    assert proc.returncode == 0, proc.stderr

print("migrate_port: ok")
