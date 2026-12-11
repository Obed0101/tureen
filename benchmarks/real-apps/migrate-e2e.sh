#!/usr/bin/env bash
# End-to-end check of `tureen migrate --from tauri --write` on pinned real
# apps: migrate, install, build the frontend, start `tureen dev` under Xvfb,
# check the first page and click through it. Run only on a disposable
# Debian or Ubuntu builder:
#   bash benchmarks/real-apps/migrate-e2e.sh [app ...]   (default: every app of migrate-e2e.json)
# Results go to out/migrate-e2e/ in the current directory. TUREEN_BIN may
# name a directory with prebuilt `tureen` and `tureen-dev-runtime`.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
out="$PWD/out/migrate-e2e" work="${E2E_WORK:-/var/tmp/migrate-e2e}"
mkdir -p "$out" "$work"
log() { echo "== $(date -u +%FT%TZ) $*"; }

log dependencies
STAGES=deps WORK="$work/ci" bash "$repo/runtime/ci/linux.sh" > "$out/deps.log" 2>&1 || { tail -40 "$out/deps.log"; exit 1; }
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends git dbus-x11 >/dev/null

log node
if [ ! -x "$work/node/bin/node" ]; then
  mkdir -p "$work/node"
  curl -fsSLo "$work/node.tar.xz" https://nodejs.org/dist/v22.24.0/node-v22.24.0-linux-x64.tar.xz
  echo "d97f6cf3dcda8aac8401ffc168b0e6b6debb387a10816752e40e4bc88de33fa2  $work/node.tar.xz" | sha256sum -c -
  tar -xJf "$work/node.tar.xz" -C "$work/node" --strip-components=1
  rm "$work/node.tar.xz"
fi
export PATH="$work/node/bin:$PATH" COREPACK_ENABLE_DOWNLOAD_PROMPT=0 COREPACK_HOME="$work/node/corepack"
corepack enable --install-directory "$work/node/bin"

bin="${TUREEN_BIN:-}"
if [ -z "$bin" ]; then
  log "build tureen and tureen-dev-runtime"
  cmake -S "$repo/runtime" -B "$work/native" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_TESTS=OFF \
    -DTUREEN_TRUSTED_KEYS= > "$out/cmake.log" 2>&1 || { tail -40 "$out/cmake.log"; exit 1; }
  cmake --build "$work/native" --target tureen tureen-dev-runtime >> "$out/cmake.log" 2>&1 \
    || { tail -60 "$out/cmake.log"; exit 1; }
  bin="$work/native"
fi
export TUREEN_DEV_RUNTIME="$bin/tureen-dev-runtime"
echo "node $(node -v), $("$bin/tureen" version 2>/dev/null | head -1)" | tee "$out/machine.txt"

log apps
xvfb-run -a -s "-screen 0 1280x800x24" dbus-run-session -- \
  python3 "$here/migrate_e2e.py" "$bin/tureen" "$here/migrate-e2e.json" "$work/apps" "$out" "$@"
