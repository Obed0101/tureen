#!/bin/sh
# `tureen create`: both templates produce a valid project; refuses to
# overwrite. Usage: create.sh <path to tureen>
set -u
T="$1"
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail() { echo "FAIL: $*"; exit 1; }
"$T" create "$dir/My Notes" --json >"$dir/out" || fail "create vanilla"
grep -q '"template":"vanilla"' "$dir/out" || fail "json output"
grep -q '"id":"com.example.my-notes"' "$dir/out" || fail "derived id"
for f in tureen.json web/index.html web/main.js web/style.css .gitignore; do
  [ -f "$dir/My Notes/$f" ] || fail "missing $f"
done
"$T" permissions explain app.getInfo --config "$dir/My Notes/tureen.json" >/dev/null || fail "app.getInfo not allowed"
"$T" info --project "$dir/My Notes" --json | grep -q '"root":"web"' || fail "info"
"$T" create "$dir/My Notes" >/dev/null 2>&1 && fail "overwrote a project"
"$T" create "$dir/v" --template vite --id org.example.v >/dev/null || fail "create vite"
for f in tureen.json package.json vite.config.js index.html src/main.js src/style.css; do
  [ -f "$dir/v/$f" ] || fail "missing vite $f"
done
grep -q '"devServer": "vite"' "$dir/v/tureen.json" || fail "vite devServer"
"$T" info --project "$dir/v" --json | grep -q '"id":"org.example.v"' || fail "vite info"
"$T" create "$dir/x" --template nope >/dev/null 2>&1
[ $? -eq 2 ] || fail "bad template exit code"
"$T" create "$dir/y" --id "bad id" >/dev/null 2>&1
[ $? -eq 2 ] || fail "bad id exit code"
"$T" create "$dir/z" --name 'a"b' >/dev/null 2>&1
[ $? -eq 2 ] || fail "bad name exit code"
echo "create: ok"
