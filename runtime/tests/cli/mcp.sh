#!/bin/sh
# `tureen mcp serve --stdio` without a session: handshake, tool list,
# project tools and errors. Usage: mcp.sh <path to tureen>
set -u
T="$1"
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail() { echo "FAIL: $*"; cat "$dir/out"; exit 1; }
"$T" create "$dir/app" >/dev/null || fail "create"
cd "$dir/app" || exit 1
XDG_RUNTIME_DIR="$dir"
export XDG_RUNTIME_DIR
"$T" mcp serve --stdio >"$dir/out" <<'IN'
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"tureen_project_info","arguments":{}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"tureen_ui_snapshot","arguments":{}}}
{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"tureen_permissions_explain","arguments":{"operation":"app.exit"}}}
{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"nope","arguments":{}}}
{"jsonrpc":"2.0","id":7,"method":"nope"}
not json
{"jsonrpc":"2.0","id":8,"method":"ping"}
IN
[ "$(wc -l <"$dir/out")" -eq 9 ] || fail "expected 9 replies"
line() { sed -n "$1p" "$dir/out"; }
line 1 | grep -q '"protocolVersion":"2025-06-18"' || fail "version negotiation"
line 1 | grep -q '"tools":{"listChanged":false}' || fail "capabilities"
for t in tureen_dev_start tureen_ui_snapshot tureen_ui_act tureen_logs_query tureen_call; do
  line 2 | grep -q "\"name\":\"$t\"" || fail "tool $t missing"
done
line 3 | grep -q '"isError":false' || fail "project_info"
line 3 | grep -q '"root":"web"' || fail "project_info content"
line 4 | grep -q 'E_SESSION_NOT_FOUND' || fail "snapshot without session"
line 4 | grep -q '"isError":true' || fail "snapshot isError"
line 5 | grep -q 'no-capability\|permission' || fail "explain"
line 6 | grep -q '"code":-32602' || fail "unknown tool"
line 7 | grep -q '"code":-32601' || fail "unknown method"
line 8 | grep -q '"code":-32700' || fail "parse error"
line 9 | grep -q '"id":8,"result":{}' || fail "ping"
python3 - "$T" <<'PY' || fail "MCP frame and envelope validation"
import json
import subprocess
import sys

frames = [
    '{"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25"}}',
    '{"id":1,"method":"ping"}',
    '{"jsonrpc":"2.0","id":true,"method":"ping"}',
    '{"jsonrpc":"2.0","id":2,"method":"ping","params":false}',
    '{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"tureen_dev_stop","arguments":{"session":false}}}',
    '{"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"tureen_dev_eval","arguments":{}}}',
    ' ' * (4 << 20) + '{}',
    '{"jsonrpc":"2.0","id":3,"method":"ping"}',
]
out = subprocess.check_output([sys.argv[1], 'mcp', 'serve', '--stdio'],
                              input='\n'.join(frames), text=True, timeout=15)
hello, *replies = map(json.loads, out.splitlines())
assert hello["result"]["protocolVersion"] == "2025-11-25"
assert [r['error']['code'] for r in replies[:-1]] == [-32600, -32600, -32602, -32602, -32602, -32700]
assert replies[1]['id'] is None and replies[-1]['result'] == {} and replies[-1]['id'] == 3
PY

# Local installation is an independent, bounded copy, not an alias for the source.
"$T" agent devices.install '{"device":"dev_local"}' --project "$dir/app" --json >"$dir/install" || fail "install"
cpdir=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["project"])' "$dir/install")
cmp "$dir/app/web/main.js" "$cpdir/web/main.js" || fail "installed module"
[ ! -e "$cpdir/.gitignore" ] || fail "copied non-frontend file"
ln -s "$dir/out" "$dir/app/web/linked"
"$T" agent devices.install '{"device":"dev_local"}' --project "$dir/app" --json >"$dir/unsafe" && fail "accepted link"
grep -q E_ASSETS "$dir/unsafe" || fail "missing link error"

"$T" schema ops --json >"$dir/schemas" || fail "schema ops"
python3 - "$dir/schemas" <<'PY' || fail "registry contract"
import json, sys
ops = json.load(open(sys.argv[1]))
expected = """project.info project.doctor project.build project.migrateReport session.start session.stop
session.list session.events devices.list devices.install app.launch app.stop app.windows ui.snapshot ui.find ui.act
ui.screenshot ui.waitFor logs.query dev.eval dev.call dev.updates dev.reload state.checkpoint state.restore
state.list test.run test.list evidence.get evidence.collect inspector.query permissions.explain audit.query
session.lock session.unlock fs.readTextFile"""
assert set(expected.split()) <= ops.keys()
assert ops["ui.act"]["required"] == ["action"]
PY

python3 - "$T" <<'PY' || fail "modern discovery and validation"
import hashlib, json, os, subprocess, sys
from pathlib import Path
meta = {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
        "io.modelcontextprotocol/clientCapabilities": {},
        "io.modelcontextprotocol/clientInfo": {"name": "contract", "version": "1"}}
def req(i, method, **params):
    return json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": {"_meta": meta, **params}})
requests = [req(1, "server/discover"), req(2, "resources/read", uri="tureen://schema/ui.act"),
            req(3, "tools/list"), req(4, "tools/call", name="tureen_ui_act", arguments={"action": "bogus"}),
            req(5, "tools/list", _meta={**meta, "io.modelcontextprotocol/protocolVersion": "unknown"}),
            req(6, "tools/list", _meta={}), req(7, "resources/read", uri="file:///outside")]
proc = subprocess.run([sys.argv[1], "mcp", "serve", "--stdio"], text=True, capture_output=True,
                      input="\n".join(requests) + "\n", check=True, timeout=10)
answers = [json.loads(line) for line in proc.stdout.splitlines()]
assert [r["id"] for r in answers] == list(range(1, 8))
assert "2026-07-28" in answers[0]["result"]["supportedVersions"]
assert json.loads(answers[1]["result"]["contents"][0]["text"])["required"] == ["action"]
listing = answers[2]["result"]
catalog = json.dumps(listing, ensure_ascii=False, separators=(",", ":")).encode()
size = len(catalog)
names = {tool["name"] for tool in listing["tools"]}
assert len(names) == len(listing["tools"]) == 27
assert {"tureen_inspector_query", "tureen_test_run", "tureen_test_list", "tureen_evidence_collect",
        "tureen_evidence_get"} <= names
estimate = (size + 3) // 4
if path := os.environ.get("MCP_SCHEMA_REPORT"):
    report = {"tools": len(names), "bytes": size, "estimatedTokens": estimate, "exclusiveLimit": 8000,
              "method": "ceil(compact UTF-8 tools/list result bytes / 4)", "sha256": hashlib.sha256(catalog).hexdigest(),
              "passed": estimate < 8000}
    Path(path).write_text(json.dumps(report, indent=2) + "\n")
assert estimate < 8000, size
assert [r["error"]["code"] for r in answers[3:]] == [-32602, -32022, -32602, -32002]
print(f"MCP catalog: {len(listing['tools'])} tools, {size} bytes, {(size + 3) // 4} estimated tokens")
PY
echo "mcp: ok"
