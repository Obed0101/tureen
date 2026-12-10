#!/usr/bin/env bash
# E6: IPC serialization in the system WebView (WebKitGTK): JSON vs CBOR vs raw
# bytes. Measures wire size, JS encode/decode time, round trip through a C
# host that decodes natively, and decoder size on both sides.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e6}"
RES="${RES:-$HERE/results}"
RUNS="${RUNS:-5}"
NODE_LINE="${NODE_LINE:-latest-v24.x}"
YYJSON_V=0.13.0 TINYCBOR_V=7.1
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  build-essential pkg-config curl ca-certificates xz-utils brotli python3 \
  libwebkit2gtk-4.1-dev xvfb xauth >/dev/null
if [ ! -x "$WORK/node/bin/node" ]; then
  python3 - "$NODE_LINE" "$WORK" <<'PY'
import hashlib, sys, tarfile, urllib.request, os
line, work = sys.argv[1], sys.argv[2]
base = f"https://nodejs.org/dist/{line}/"
sums = urllib.request.urlopen(base + "SHASUMS256.txt").read().decode()
name = next(l.split()[1] for l in sums.splitlines() if l.endswith("-linux-x64.tar.xz"))
want = next(l.split()[0] for l in sums.splitlines() if l.endswith(name))
data = urllib.request.urlopen(base + name).read()
if hashlib.sha256(data).hexdigest() != want:
    sys.exit("node checksum mismatch")
p = os.path.join(work, name); open(p, "wb").write(data)
with tarfile.open(p) as t:
    t.extractall(work, filter="data")
os.rename(os.path.join(work, name[:-len(".tar.xz")]), os.path.join(work, "node"))
PY
fi
export PATH="$WORK/node/bin:$PATH" npm_config_cache="$WORK/npm-cache" npm_config_update_notifier=false

log "JS side: bundle page and measure decoder size"
JS="$WORK/js"; rm -rf "$JS"; mkdir -p "$JS"; cp "$HERE/bench.js" "$JS/"
(cd "$JS" && npm init -y >/dev/null && npm install --silent --no-audit --no-fund cbor-x esbuild)
(cd "$JS" && npx esbuild bench.js --bundle --minify --format=iife --outfile=bench.min.js --log-level=warning)
python3 - "$JS/bench.min.js" "$WORK/page.html" <<'PY'
import sys
js = open(sys.argv[1]).read().replace("</script", "<\\/script")
open(sys.argv[2], "w").write(f'<!doctype html><meta charset="utf-8"><title>E6</title><script>{js}</script>\n')
PY
printf 'export { decode } from "cbor-x";\n' > "$JS/dec.js"
printf 'export { encode, decode } from "cbor-x";\n' > "$JS/both.js"
(cd "$JS" && for e in dec both; do npx esbuild $e.js --bundle --minify --format=esm --outfile=$e.min.js --log-level=warning; done)
python3 - "$JS" "$RES/js_decoder_size.json" <<'PY'
import json, os, subprocess, sys, gzip
d, out = sys.argv[1], sys.argv[2]
ver = json.load(open(os.path.join(d, "node_modules/cbor-x/package.json")))["version"]
res = {"cbor-x": ver, "esbuild": json.load(open(os.path.join(d, "node_modules/esbuild/package.json")))["version"]}
for e in ["dec", "both"]:
    b = open(os.path.join(d, f"{e}.min.js"), "rb").read()
    br = subprocess.run(["brotli", "-q", "11", "-c"], input=b, capture_output=True, check=True).stdout
    res[{"dec": "decode_only", "both": "encode_decode"}[e]] = {"min": len(b), "gzip": len(gzip.compress(b, 9)), "br": len(br)}
json.dump(res, open(out, "w"), indent=2); print(json.dumps(res, indent=2))
PY

log "native side: yyjson $YYJSON_V and tinycbor $TINYCBOR_V from source"
SRC="$WORK/src"; rm -rf "$SRC"; mkdir -p "$SRC"
curl -sSfL "https://github.com/ibireme/yyjson/archive/refs/tags/$YYJSON_V.tar.gz" -o "$SRC/yyjson.tgz"
curl -sSfL "https://github.com/intel/tinycbor/archive/refs/tags/v$TINYCBOR_V.tar.gz" -o "$SRC/tinycbor.tgz"
(cd "$SRC" && sha256sum yyjson.tgz tinycbor.tgz > sha256.txt && tar xzf yyjson.tgz && tar xzf tinycbor.tgz)
YS="$SRC/yyjson-$YYJSON_V/src" TS="$SRC/tinycbor-$TINYCBOR_V/src"
printf '#ifndef CBOR_API\n#define CBOR_API\n#endif\n' > "$TS/tinycbor-export.h"
printf '#define TINYCBOR_VERSION_MAJOR 7\n#define TINYCBOR_VERSION_MINOR 1\n#define TINYCBOR_VERSION_PATCH 0\n' > "$TS/tinycbor-version.h"
OBJ="$WORK/obj"; rm -rf "$OBJ"; mkdir -p "$OBJ"
# Decoder-only builds for size: yyjson reader, tinycbor parser + validation.
YYF="-DYYJSON_DISABLE_WRITER=1 -DYYJSON_DISABLE_UTILS=1 -DYYJSON_DISABLE_INCR_READER=1"
cc -Os -c $YYF -I"$YS" "$YS/yyjson.c" -o "$OBJ/yyjson.o"
for f in cborparser cborvalidation cborparser_float; do cc -Os -c -I"$TS" "$TS/$f.c" -o "$OBJ/$f.o"; done
python3 - "$OBJ" "$RES/native_decoder_size.json" "$YYJSON_V" "$TINYCBOR_V" "$SRC/sha256.txt" <<'PY'
import json, subprocess, sys, os
obj, out, yv, tv, sums = sys.argv[1:6]
def text(files):
    o = subprocess.run(["size", "-t", *files], capture_output=True, text=True, check=True).stdout.splitlines()[-1].split()
    return {"text": int(o[0]), "data": int(o[1]), "bss": int(o[2])}
res = {"yyjson": {"version": yv, **text([os.path.join(obj, "yyjson.o")])},
       "tinycbor": {"version": tv, **text([os.path.join(obj, f + ".o") for f in ["cborparser", "cborvalidation", "cborparser_float"]])},
       "sources_sha256": open(sums).read().split("\n")[:2],
       "note": "object sizes before linking, -Os x86_64; yyjson reader only"}
json.dump(res, open(out, "w"), indent=2); print(json.dumps(res, indent=2))
PY
cc -O2 -o "$WORK/host" "$HERE/host.c" $YYF -I"$YS" -I"$TS" "$YS/yyjson.c" \
  "$TS/cborparser.c" "$TS/cborvalidation.c" "$TS/cborparser_float.c" "$TS/cborerrorstrings.c" \
  $(pkg-config --cflags --libs webkit2gtk-4.1)

log "measure (runs=$RUNS)"
: > "$RES/runs.ndjson"
for i in $(seq 1 "$RUNS"); do
  TUREEN_PAGE="$WORK/page.html" xvfb-run -a -s "-screen 0 1280x800x24" timeout 600 "$WORK/host" 2>/dev/null \
    | python3 -c '
import json, sys
run = {"run": int(sys.argv[1]), "native": []}
for l in sys.stdin:
    if l.startswith("RESULT "): run["page"] = json.loads(l[7:])
    elif l.startswith("NATIVE "): run["native"].append(json.loads(l[7:]))
print(json.dumps(run))' "$i" | tee -a "$RES/runs.ndjson" | cut -c1-200
done
echo "{\"webkitgtk\": \"$(pkg-config --modversion webkit2gtk-4.1)\"}" > "$RES/versions.json"

log "summary"
python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
