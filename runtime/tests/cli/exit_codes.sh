#!/bin/sh
# Exit codes of `tureen` (specs/product/DEVELOPER_EXPERIENCE.md#exit-codes).
# Usage: exit_codes.sh <path to tureen>
set -u
T="$1"
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail=0
expect() {
  want=$1
  shift
  "$@" >"$dir/out" 2>"$dir/err"
  got=$?
  if [ "$got" -ne "$want" ]; then
    echo "FAIL: exit $got, expected $want: $*"
    cat "$dir/out" "$dir/err"
    fail=1
  fi
}
expect 2 "$T"
expect 2 "$T" no-such-command
expect 0 "$T" --help
expect 2 "$T" snapshot --bogus
expect 3 "$T" permissions explain app.exit --config "$dir/missing.json"
printf '{"app":{"id":"x"}}' >"$dir/bad.json"
expect 3 "$T" permissions explain app.exit --config "$dir/bad.json"
mkdir "$dir/empty"
expect 3 "$T" dev --project "$dir/empty"
expect 3 "$T" snapshot --project "$dir/empty"
printf '{"app":{"id":"com.example.x","name":"x","version":"1.0.0"},"frontend":{"root":"nope"}}' >"$dir/empty/tureen.json"
expect 3 "$T" dev --project "$dir/empty"
# No session running for this project.
printf '{"app":{"id":"com.example.y","name":"y","version":"1.0.0"}}' >"$dir/empty/tureen.json"
expect 9 env XDG_RUNTIME_DIR="$dir" "$T" snapshot --project "$dir/empty" --json
grep -q '"code":"E_SESSION_NOT_FOUND"' "$dir/out" || { echo "FAIL: no E_SESSION_NOT_FOUND"; cat "$dir/out"; fail=1; }
expect 9 env XDG_RUNTIME_DIR="$dir" "$T" session stop s_00000000
# The hello must be authenticated even when it contains a numeric message id.
cat >"$dir/runtime" <<'PY'
#!/usr/bin/env python3
import json
import os
import socket

with socket.socket(socket.AF_UNIX) as conn:
    conn.settimeout(5)
    conn.connect(os.environ["TUREEN_DEV_SOCKET"])
    conn.sendall(b'{"type":"hello","id":0}\n')
    assert conn.recv(1) == b""
with socket.socket(socket.AF_UNIX) as conn:
    conn.connect(os.environ["TUREEN_DEV_SOCKET"])
    hello = {"type": "hello", "id": 0, "token": os.environ["TUREEN_DEV_TOKEN"]}
    conn.sendall(json.dumps(hello).encode() + b"\n")
    conn.recv(4096)
PY
chmod 0700 "$dir/runtime"
expect 0 env XDG_RUNTIME_DIR="$dir" TUREEN_DEV_RUNTIME="$dir/runtime" "$T" dev --project "$dir/empty" --detach --no-vite
expect 0 env XDG_RUNTIME_DIR="$dir" "$T" session stop --project "$dir/empty"
printf '{"session":"s_stale","socket":"%s","pid":2147483647}' "$dir/keep" >"$dir/tureen/s_stale.json"
touch "$dir/keep"
expect 0 env XDG_RUNTIME_DIR="$dir" "$T" session list --json
[ -f "$dir/keep" ] || { echo "FAIL: stale record affected unrelated file"; fail=1; }
dd if=/dev/zero of="$dir/large.json" bs=1048576 count=5 2>/dev/null
expect 3 "$T" permissions list --config "$dir/large.json"
# The session directory must be private.
chmod 0755 "$dir/tureen"
expect 4 env XDG_RUNTIME_DIR="$dir" "$T" session list
# doctor warns about two capabilities granting the same permission.
mkdir "$dir/overlap"
cat >"$dir/overlap/tureen.json" <<'JSON'
{
  "app": { "id": "com.example.overlap", "name": "o", "version": "1.0.0" },
  "windows": [{ "label": "main" }],
  "frontend": { "root": "." },
  "capabilities": [
    { "id": "a", "windows": ["main"], "permissions": ["window:*"] },
    { "id": "b", "windows": ["*"], "permissions": ["window:read", "app:read"] }
  ]
}
JSON
env XDG_RUNTIME_DIR="$dir" "$T" doctor --project "$dir/overlap" --json >"$dir/out" 2>&1
grep -q 'capabilities \\"a\\" and \\"b\\" both grant window:read' "$dir/out" \
  || { echo "FAIL: no overlapping grant warning"; cat "$dir/out"; fail=1; }
[ "$fail" -eq 0 ] && echo "exit codes: ok"
exit "$fail"
