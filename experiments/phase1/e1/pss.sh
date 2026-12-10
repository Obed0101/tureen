#!/usr/bin/env bash
# E1 follow-up: per-process and per-mapping PSS of the C and Zig prototypes,
# to find the cause of the extra ~7 MB of Zig ReleaseSafe seen in E1 runs 3
# and 4. Builds A and C exactly as run.sh does (no Rust). Disposable builder.
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e1pss}"
RES="${RES:-$HERE/results/linux}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
RUNS="${RUNS:-5}"
mkdir -p "$WORK" "$RES"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  libwebkit2gtk-4.1-dev build-essential pkg-config curl ca-certificates xz-utils xvfb xauth python3 >/dev/null
if [ ! -f "$WORK/zig.path" ]; then
  python3 - "$ZIG_VERSION" "$WORK" <<'PY'
import hashlib, json, sys, tarfile, urllib.request, platform, os
ver, work = sys.argv[1], sys.argv[2]
arch = {"x86_64": "x86_64", "aarch64": "aarch64"}[platform.machine()]
idx = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))
entry = idx[ver][f"{arch}-linux"]
data = urllib.request.urlopen(entry["tarball"]).read()
if hashlib.sha256(data).hexdigest() != entry["shasum"]:
    sys.exit("zig tarball checksum mismatch")
path = os.path.join(work, "zig.tar.xz")
open(path, "wb").write(data)
with tarfile.open(path) as t:
    t.extractall(os.path.join(work, "zig"), filter="data")
PY
  find "$WORK/zig" -maxdepth 2 -name zig -type f | head -1 > "$WORK/zig.path"
fi
ZIG="$(cat "$WORK/zig.path")"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
B="$WORK/build"; rm -rf "$B"; mkdir -p "$B"
cp -r "$HERE/c" "$HERE/zig" "$B/"
cp "$HERE/web/index.html" "$B/zig/src/index.html"
python3 - "$HERE/web/index.html" "$B/c/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
body = ",".join(str(b) for b in data)
open(sys.argv[2], "w").write(f"static const unsigned char index_html[] = {{{body}}};\nstatic const unsigned int index_html_len = {len(data)};\n")
PY
libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"
cc -Os -s -o "$B/e1-c" "$B/c/main.c" $(pkg-config --cflags --libs $libs)
multi="/usr/lib/$(gcc -dumpmachine)"
L=$(pkg-config --libs-only-l $libs); LP=$(pkg-config --libs-only-L $libs)
for mode in ReleaseSafe ReleaseSmall; do
  (cd "$B/zig" && "$ZIG" build-exe src/main.zig -O $mode -fstrip -lc -L"$multi" $LP $L -femit-bin="$B/e1-zig-$mode")
done
for b in e1-c e1-zig-ReleaseSafe e1-zig-ReleaseSmall; do
  echo "== $b"; readelf -lW "$B/$b" | grep -E 'GNU_STACK|LOAD|TLS' || true
done > "$RES/pss-segments.txt"
# Unstripped ReleaseSafe build: largest thread-local and data symbols.
(cd "$B/zig" && "$ZIG" build-exe src/main.zig -O ReleaseSafe -lc -L"$multi" $LP $L -femit-bin="$B/e1-zig-safe-syms")
readelf -sW "$B/e1-zig-safe-syms" | awk '$4=="TLS" || $4=="OBJECT" {print $3, $4, $8}' | sort -n -r | head -25 > "$RES/pss-zig-safe-symbols.txt"
xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/pss_breakdown.py" "$RUNS" "$RES/pss-breakdown.json" \
  "$B/e1-c" "$B/e1-zig-ReleaseSafe" "$B/e1-zig-ReleaseSmall"
