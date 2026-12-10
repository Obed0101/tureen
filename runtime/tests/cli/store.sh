#!/bin/sh
# Store, lockfile and `tureen build` without a pinned key (unit builds pin
# none): downloads must be refused, offline builds fail clearly, and the
# cache commands work on an empty store. The signed flow (fetch, tamper
# checks, build, GC) runs in runtime/ci/dist_check.py.
# Usage: store.sh <path to tureen> <path to tureen-release>
set -u
T="$1"
R="$2"
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
fail() { echo "FAIL: $*"; exit 1; }
export TUREEN_HOME="$dir/th"
unset TUREEN_RELEASE_ORIGIN
code() { "$@" >"$dir/out" 2>&1; echo $?; }

"$T" cache status --json | grep -q '"ok":true' || fail "cache status"
[ -d "$dir/th/store/b3" ] || fail "store layout"
"$T" cache gc --json | grep -q '"freed":0' || fail "gc on empty store"
"$T" runtime list --json | grep -q '"runtimes":\[\]' || fail "runtime list"
"$T" cache budget 10MiB --json | grep -q '"budget":10485760' || fail "budget set"
"$T" cache budget --json | grep -q '"budget":10485760' || fail "budget read"
[ "$(code "$T" cache budget 1 --json)" = 2 ] || fail "tiny budget accepted"
[ "$(code "$T" cache budget 999999999999999GiB --json)" = 2 ] || fail "overflowing budget accepted"
[ "$(code "$T" cache nope)" = 2 ] || fail "unknown cache command"

# An origin laid out by tureen-release; this build trusts no key.
printf 'runtime bytes' >"$dir/tureen-runtime"
chmod +x "$dir/tureen-runtime"
[ "$(code "$R" runtime --version 0.6.0 --target linux-x64 --profile 'a/b' --out "$dir/bad" "$dir/tureen-runtime")" = 2 ] || fail "invalid release profile"
[ "$(code "$T" runtime fetch --profile 'a/b' --no-lock --offline)" = 2 ] || fail "invalid store profile"
"$R" runtime --version 0.6.0 --target linux-x64 --flavor release --out "$dir/origin" "$dir/tureen-runtime" \
  >/dev/null || fail "tureen-release"
grep -q '"mode":"exec"' "$dir/origin/v0.6.0/runtime-linux-x64-minimal-release.json" || fail "manifest exec mode"
[ "$(code "$T" runtime fetch --origin "$dir/origin" --target linux-x64 --flavor release --no-lock --json)" = 6 ] \
  || fail "fetch without a trusted key"
grep -q E_NO_TRUSTED_KEY "$dir/out" || fail "E_NO_TRUSTED_KEY"
manifest="$dir/origin/v0.6.0/runtime-linux-x64-minimal-release.json"
hash=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["files"][0]["blake3"])' "$manifest")
index="$dir/th/index/runtime/0.6.0/linux-x64/minimal"
bucket="$dir/th/store/b3/$(printf %.2s "$hash")"
mkdir -p "$index" "$bucket"
cp "$manifest" "$index/release.json"
cp "$dir/tureen-runtime" "$bucket/$hash"
[ "$(code "$T" runtime fetch --target linux-x64 --flavor release --no-lock --offline)" != 0 ] || fail "unsigned cache hit"
[ "$(code "$T" runtime fetch --origin "http://127.0.0.1:1/x" --no-lock --json)" = 2 ] || fail "plain http origin"
[ "$(code "$T" runtime fetch --origin "$dir/nowhere" --no-lock --json)" = 4 ] || fail "missing origin dir"
[ "$(code "$T" cache import "$dir/origin" --json)" = 2 ] || fail "import without signatures"

# Builds.
"$T" create "$dir/app" >/dev/null || fail "create"
[ "$(code "$T" build --project "$dir/app" --offline --json)" = 9 ] || fail "offline build without runtime"
grep -q E_NOT_IN_STORE "$dir/out" || fail "E_NOT_IN_STORE"
for fmt in deb rpm appimage; do
  [ "$(code "$T" build --project "$dir/app" --target linux-x64 --format "$fmt" --offline --json)" = 9 ] ||
    fail "$fmt did not require the verified runtime"
done
for fmt in nsis msi; do
  [ "$(code "$T" build --project "$dir/app" --target windows-x64 --format "$fmt" --offline --json)" = 9 ] ||
    fail "$fmt did not require the Windows runtime"
done
[ "$(code "$T" build --project "$dir/app" --format msi --json)" = 4 ] || fail "unsupported format"
[ "$(code "$T" build --project "$dir/app" --target plan9-x64 --json)" = 2 ] || fail "unknown target"
echo '{"lockfileVersion": 7}' >"$dir/app/tureen.lock"
[ "$(code "$T" build --project "$dir/app" --offline --json)" = 3 ] || fail "invalid lockfile"
rm "$dir/app/tureen.lock"
mkdir -p "$dir/app/.tureen/build" && echo x >"$dir/app/.tureen/build/f"
"$T" clean --project "$dir/app" --json | grep -q '"ok":true' || fail "clean"
[ -e "$dir/app/.tureen" ] && fail "clean left .tureen"
echo "store: ok"
