#!/usr/bin/env bash
# Run only on a disposable Debian or Ubuntu builder, one app per machine:
#   bash benchmarks/real-apps/run-linux.sh <app> [hosts]
# Results go to out/<app>/ in the current directory. BENCH_MINUTES is the
# job time limit; series stop 15 minutes before it and report missing samples.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
export app="$1" hosts="${2:-tauri tureen}"
export BENCH_RUNS="${BENCH_RUNS:-30}"
export BENCH_DEADLINE="$(( $(date +%s) + (${BENCH_MINUTES:-240} - 15) * 60 ))"
export raw="$PWD/out/$app" work="${BENCH_WORK:-/var/tmp/real-apps}"
if [ -e "$raw" ] || [ -e "$work" ]; then
  echo "use a fresh result and work directory; refusing to mix observations" >&2; exit 1
fi
mkdir -p "$raw" "$work"
log() { echo "== $(date -u +%FT%TZ) $*"; }
config() { python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))[sys.argv[2]][sys.argv[3]])' "$here/apps.json" "$app" "$1"; }

log dependencies
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  build-essential cmake ninja-build pkg-config git curl ca-certificates file xz-utils python3 \
  libwebkit2gtk-4.1-dev libayatana-appindicator3-dev librsvg2-dev libxdo-dev libssl-dev zlib1g-dev \
  libdbus-1-dev libsecret-1-dev libasound2-dev minisign xvfb xauth dbus dbus-x11 util-linux imagemagick x11-apps xdotool >/dev/null

log node
mkdir -p "$work/node"
curl -fsSLo "$work/node.tar.xz" https://nodejs.org/dist/v22.24.0/node-v22.24.0-linux-x64.tar.xz
echo "d97f6cf3dcda8aac8401ffc168b0e6b6debb387a10816752e40e4bc88de33fa2  $work/node.tar.xz" | sha256sum -c -
tar -xJf "$work/node.tar.xz" -C "$work/node" --strip-components=1
rm "$work/node.tar.xz"
export PATH="$work/node/bin:$PATH" COREPACK_ENABLE_DOWNLOAD_PROMPT=0 COREPACK_HOME="$work/node/corepack"

log source
git init -q "$work/source"
git -C "$work/source" fetch -q --depth 1 "$(config repo)" "$(config commit)"
git -C "$work/source" checkout -q FETCH_HEAD
python3 "$here/inventory.py" "$work/source" $(python3 -c 'import json,sys;print(*json.load(open(sys.argv[1]))[sys.argv[2]]["frontend"])' "$here/apps.json" "$app") \
  > "$raw/inventory.json"
if [[ "$(config install)" == *pnpm* ]]; then
  corepack enable --install-directory "$work/node/bin"
  (cd "$work/source" && pnpm --version)
fi

log rust
export CARGO_HOME="$work/cargo" RUSTUP_HOME="$work/rustup"
toolchain=1.100.1
for f in "$work/source/rust-toolchain.toml" "$work/source/src-tauri/rust-toolchain.toml"; do
  [ -f "$f" ] && toolchain="$(sed -nE 's/^channel *= *"([^"]+)".*/\1/p' "$f")"
done
curl -fsSLo "$work/rustup-init" 'https://static.rust-lang.org/rustup/archive/1.28.2/x86_64-unknown-linux-gnu/rustup-init'
echo "20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c  $work/rustup-init" | sha256sum -c -
chmod +x "$work/rustup-init"
"$work/rustup-init" -y -q --no-modify-path --profile minimal --default-toolchain "$toolchain"
rm "$work/rustup-init"
export PATH="$CARGO_HOME/bin:$PATH"
(cd "$work/source/src-tauri" && rustc -V && cargo -V)

if [[ " $hosts " == *" tureen "* ]]; then
  log tureen
  mkdir -p "$work/bin" "$work/key"
  minisign -G -W -p "$work/key/pub" -s "$work/key/sec"
  cmake -S "$repo/runtime" -B "$work/native" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_TESTS=OFF \
    -DTUREEN_RUNTIME_PROFILE=full -DTUREEN_TRUSTED_KEYS="$(sed -n '2p' "$work/key/pub")" > "$raw/tureen-cmake.log"
  cmake --build "$work/native" -j "$(nproc)" --target tureen tureen-runtime tureen-release >> "$raw/tureen-cmake.log"
  strip -o "$work/bin/tureen" "$work/native/tureen"
  strip -o "$work/bin/tureen-runtime" "$work/native/tureen-runtime"
  cp "$repo/runtime/NOTICES.txt" "$work/bin/THIRD_PARTY_NOTICES.txt"
  "$work/bin/tureen" version --json > "$raw/tureen-version.json"
  version="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["version"])' "$raw/tureen-version.json")"
  manifest="$("$work/native/tureen-release" runtime --version "$version" --target linux-x64 --profile full \
    --flavor release --out "$work/origin" "$work/bin/tureen-runtime" "$work/bin/THIRD_PARTY_NOTICES.txt")"
  minisign -S -s "$work/key/sec" -m "$manifest" -t 'real-app benchmark runtime'
  rm -rf "$work/native"
fi

log machine
{
  echo "date: $(date -u +%FT%TZ)"
  grep -E '^PRETTY_NAME=' /etc/os-release
  echo "kernel: $(uname -r)"
  lscpu | grep -E '^(Model name|Architecture|CPU\(s\)):'
  free -m | awk '/Mem:/{print "memory: " $2 " MiB"}'
  df -B1 --output=size,avail "$work" | tail -1 | awk '{print "disk: " $1 " bytes, " $2 " free"}'
  echo "filesystem: $(stat -f -c %T "$work")"
  echo "gcc: $(gcc -dumpfullversion)"
  echo "gtk: $(pkg-config --modversion gtk+-3.0)"
  echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
  echo "node: $(node -v)"; echo "npm: $(npm -v)"
  command -v pnpm >/dev/null && echo "pnpm: $(cd "$work/source" && pnpm -v)"
  echo "rustup: $(rustup --version 2>/dev/null)"
  echo "rustc: $(rustc -V)"; echo "cargo: $(cargo -V)"
  echo "rustc wrapper: ${RUSTC_WRAPPER:-none}"
  echo "app: $app $(config commit)"
} | tee "$raw/machine.txt"

log measure
# Memory and disk every 30 s, to diagnose lost builders.
while sleep 30; do echo "$(date -u +%T) $(free -m | awk '/Mem:/{print "used " $3 " avail " $7}') $(df -B1M --output=avail "$work" | tail -1) MiB free"; done > "$raw/resources.log" 2>&1 &
status=0
python3 "$here/measure.py" || status=$?
python3 "$here/report.py" "$raw" --runs "$BENCH_RUNS" > "$raw/summary.json" || status=1
df -h "$work" | tee "$raw/disk-after.txt"
log "done ($status)"
exit "$status"
