#!/usr/bin/env bash
# E7: asset pack compression. Builds real Vite outputs, compresses every file
# with each codec setting, measures ratio, decode time and decoder size, and
# checks whether WebKitGTK decodes Content-Encoding on custom-scheme bodies.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e7}"
RES="${RES:-$HERE/results}"
ITERS="${ITERS:-30}"
NODE_LINE="${NODE_LINE:-latest-v24.x}"
ZSTD_V=1.5.7 BROTLI_V=1.1.0 ZLIB_V=1.3.1
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  build-essential pkg-config curl ca-certificates xz-utils zstd brotli python3 \
  libwebkit2gtk-4.1-dev xvfb xauth >/dev/null

# Node.js from the official tarball, checked against the published SHASUMS256.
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
echo "node $(node -v), npm $(npm -v), zstd $(zstd -V | head -1), brotli $(brotli --version 2>&1 | head -1)"

log "frontend builds (Vite templates + heavy)"
APPS="$WORK/apps"; rm -rf "$APPS"; mkdir -p "$APPS"
CV="$(npm view create-vite version)"
for t in vanilla-ts react-ts vue-ts svelte-ts; do
  (cd "$APPS" && npx --yes "create-vite@$CV" "$t" --template "$t" --no-interactive </dev/null 2>&1 | tail -20)
  (cd "$APPS/$t" && npm install --silent --no-audit --no-fund && npm run -s build 2>&1 | tail -20)
done
# heavy: React template plus real libraries pulled in whole (namespace import
# kept alive), approximating the 5 MB "heavy" reference app.
(cd "$APPS" && npx --yes "create-vite@$CV" heavy --template react-ts --no-interactive </dev/null 2>&1 | tail -20)
(cd "$APPS/heavy" && npm install --silent --no-audit --no-fund echarts three marked date-fns \
  && cat >> src/main.tsx <<'TS'

import * as echarts from "echarts";
import * as THREE from "three";
import * as marked from "marked";
import * as dateFns from "date-fns";
(globalThis as any).__heavy = [echarts, THREE, marked, dateFns].map((m) => Object.keys(m).length);
TS
  npx vite build 2>&1 | tail -20)  # bundle only: skip the template's tsc type check
VITE_V="$(cd "$APPS/react-ts" && node -p 'require("vite/package.json").version')"
echo "{\"create_vite\": \"$CV\", \"vite\": \"$VITE_V\", \"node\": \"$(node -v)\"}" > "$RES/versions.json"

log "decoders from source (decoder-only builds)"
SRC="$WORK/src"; rm -rf "$SRC"; mkdir -p "$SRC"
fetch() { curl -sSfL "$1" -o "$SRC/$2"; sha256sum "$SRC/$2" | cut -d' ' -f1; }
z1=$(fetch "https://github.com/facebook/zstd/releases/download/v$ZSTD_V/zstd-$ZSTD_V.tar.gz" zstd.tgz)
b1=$(fetch "https://github.com/google/brotli/archive/refs/tags/v$BROTLI_V.tar.gz" brotli.tgz)
g1=$(fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_V/zlib-$ZLIB_V.tar.gz" zlib.tgz)
for a in zstd brotli zlib; do tar -C "$SRC" -xzf "$SRC/$a.tgz"; done
echo "{\"zstd\": [\"$ZSTD_V\", \"$z1\"], \"brotli\": [\"$BROTLI_V\", \"$b1\"], \"zlib\": [\"$ZLIB_V\", \"$g1\"]}" > "$RES/decoder_sources.json"
ZS="$SRC/zstd-$ZSTD_V/lib" BS="$SRC/brotli-$BROTLI_V/c" GS="$SRC/zlib-$ZLIB_V"
BIN="$WORK/bin"; mkdir -p "$BIN"
CF="-Os -s -ffunction-sections -fdata-sections -Wl,--gc-sections"
cc $CF -o "$BIN/bench-none" "$HERE/bench.c"
cc $CF -DCODEC_GZIP -I"$GS" -o "$BIN/bench-gzip" "$HERE/bench.c" \
  "$GS"/{inflate,inftrees,inffast,adler32,crc32,zutil}.c
cc $CF -DCODEC_BR -I"$BS/include" -o "$BIN/bench-br" "$HERE/bench.c" "$BS"/dec/*.c "$BS"/common/*.c
cc $CF -DCODEC_ZSTD -I"$ZS" -o "$BIN/bench-zstd" "$HERE/bench.c" \
  "$ZS"/decompress/*.c "$ZS"/decompress/*.S "$ZS"/common/*.c
# zstd's documented size-reduction switches for the decoder
cc $CF -DCODEC_ZSTD -DHUF_FORCE_DECOMPRESS_X1 -DZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT \
  -DZSTD_NO_INLINE -DZSTD_STRIP_ERROR_STRINGS -DZSTD_DISABLE_ASM -I"$ZS" -o "$BIN/bench-zstd-small" \
  "$HERE/bench.c" "$ZS"/decompress/*.c "$ZS"/common/*.c
python3 - "$BIN" "$RES/decoders.json" <<'PY'
import json, os, subprocess, sys
b, out = sys.argv[1], sys.argv[2]
base = os.path.getsize(os.path.join(b, "bench-none"))
res = {}
for n in ["gzip", "br", "zstd", "zstd-small"]:
    p = os.path.join(b, f"bench-{n}")
    xz = len(subprocess.run(["xz", "-9e", "-c", p], capture_output=True, check=True).stdout)
    res[n] = {"binary_bytes": os.path.getsize(p), "decoder_bytes": os.path.getsize(p) - base, "binary_xz": xz}
res["baseline_bytes"] = base
json.dump(res, open(out, "w"), indent=2); print(json.dumps(res, indent=2))
PY

log "compress and decode"
PK="$WORK/packs"; rm -rf "$PK"
for app in vanilla-ts react-ts vue-ts svelte-ts heavy; do
  python3 "$HERE/prepare.py" "$APPS/$app/dist" "$PK/$app" > "$RES/sizes-$app.json"
  for cfg in none gzip-9 br-5 br-11 zstd-3 zstd-19; do
    case $cfg in none) b=none ;; gzip-*) b=gzip ;; br-*) b=br ;; zstd-*) b=zstd ;; esac
    printf '{"app": "%s", "config": "%s", "decoder": "%s", "result": ' "$app" "$cfg" "$b"
    "$BIN/bench-$b" "$PK/$app/$cfg/manifest.txt" "$ITERS" | tr -d '\n'
    echo "}"
    if [ "$b" = zstd ]; then
      printf '{"app": "%s", "config": "%s", "decoder": "zstd-small", "result": ' "$app" "$cfg"
      "$BIN/bench-zstd-small" "$PK/$app/$cfg/manifest.txt" "$ITERS" | tr -d '\n'; echo "}"
    fi
  done
done | tee "$RES/decode.ndjson"

log "WebKitGTK Content-Encoding on custom-scheme responses"
cc -O2 -o "$BIN/encoding" "$HERE/encoding.c" $(pkg-config --cflags --libs webkit2gtk-4.1)
PAGE="$HERE/../e1/web/index.html"; E="$WORK/enc"; mkdir -p "$E"
cp "$PAGE" "$E/identity"; gzip -9 -n -c "$PAGE" > "$E/gzip"
brotli -q 11 -c "$PAGE" > "$E/br"; zstd -19 -q -c "$PAGE" > "$E/zstd"
{
  for enc in identity gzip br zstd; do
    h="$enc"; [ "$enc" = identity ] && h=""
    if TUREEN_ENC="$h" TUREEN_BODY="$E/$enc" xvfb-run -a timeout 40 "$BIN/encoding" >/dev/null 2>&1; then r=decoded; else r=not_decoded; fi
    echo "{\"content_encoding\": \"$enc\", \"result\": \"$r\"}"
  done
  # control: compressed body without the header must fail
  if TUREEN_ENC="" TUREEN_BODY="$E/br" xvfb-run -a timeout 40 "$BIN/encoding" >/dev/null 2>&1; then r=ran; else r=failed_as_expected; fi
  echo "{\"control_br_without_header\": \"$r\"}"
  echo "{\"webkitgtk\": \"$(pkg-config --modversion webkit2gtk-4.1)\"}"
} | tee "$RES/engine_encoding.ndjson"

log "summary"
python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
