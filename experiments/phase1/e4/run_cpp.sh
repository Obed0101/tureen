#!/usr/bin/env bash
# E4 follow-up (2026-12-10): the same three module-selection mechanisms for
# hardened C++ (ADR 0004). Same page, same checks (measure.py), separate
# output. Intended for a disposable Linux builder (Debian/Ubuntu, sudo).
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e4-cpp}"
RES="${RES:-$HERE/results/cpp}"
RUNS="${RUNS:-30}"
B="$WORK/build"; OUT="$WORK/out"
SQLITE_CRATE=libsqlite3-sys-0.40.0
SQLITE_CRATE_SHA256=b06e69070b7e12262b0cd90832f0a7396f142a2b330181255562decf9f0c6215

log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
since() { python3 -c "import time;print(round(time.monotonic()-$1,2))"; }
record() { # record <json-file> <key> <value-json>
  python3 - "$@" <<'PY'
import json, os, sys
f, k, v = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
d = json.load(open(f)) if os.path.exists(f) else {}
d[k] = v
json.dump(d, open(f, "w"), indent=2)
PY
}

MODS_STANDARD="fs clipboard dialog shell notification menu"
MODS_FULL="$MODS_STANDARD store process sql"
mods_of() { case "$1" in minimal) echo "" ;; standard) echo "$MODS_STANDARD" ;; full) echo "$MODS_FULL" ;; esac; }

# Hardening flags from ADR 0004 (Linux, GCC). -Os to match the size-oriented
# Rust (opt-level "s") and Zig builds; FORTIFY needs optimization on.
HARD=(-Os -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong
      -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero)
CXXSTD=(-std=c++17 -Wall -Wextra -Werror=format-security)
LDHARD=(-Wl,-z,relro,-z,now,-z,noexecstack -Wl,--as-needed -s)
# SQLite: the unconditional defines of libsqlite3-sys 0.40.0 build.rs for a
# non-Windows target (the same amalgamation the Rust and Zig builds link).
SQLDEFS=(-DSQLITE_CORE -DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_ENABLE_API_ARMOR
  -DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_FTS3
  -DSQLITE_ENABLE_FTS3_PARENTHESIS -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_JSON1
  -DSQLITE_ENABLE_LOAD_EXTENSION=1 -DSQLITE_ENABLE_RTREE -DSQLITE_ENABLE_STAT4
  -DSQLITE_SOUNDEX -DSQLITE_THREADSAFE=1 -DSQLITE_USE_URI -DHAVE_USLEEP=1
  -DHAVE_ISNAN -D_POSIX_THREAD_SAFE_FUNCTIONS -DHAVE_LOCALTIME_R)

deps() {
  log "system dependencies"
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    libwebkit2gtk-4.1-dev build-essential pkg-config curl ca-certificates xz-utils \
    xvfb xauth python3 binutils >/dev/null
  {
    echo "date: $(date -u +%FT%TZ)"
    uname -sr | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/'
    grep -E '^PRETTY_NAME=' /etc/os-release || true
    echo "cpus: $(nproc)"; free -m | sed -n 2p
    echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
    echo "gtk3: $(pkg-config --modversion gtk+-3.0)"
    echo "c++: $(c++ --version | head -1)"
    echo "ld: $(ld --version | head -1)"
  } | tee "$RES/probe.txt"
}

sqlite_src() {
  log "SQLite amalgamation from $SQLITE_CRATE"
  if [ ! -f "$WORK/sqlite/sqlite3.c" ]; then
    curl -sSfL "https://static.crates.io/crates/libsqlite3-sys/$SQLITE_CRATE.crate" -o "$WORK/sqlite.crate"
    echo "$SQLITE_CRATE_SHA256  $WORK/sqlite.crate" | sha256sum -c -
    mkdir -p "$WORK/sqlite"
    tar -xzf "$WORK/sqlite.crate" -C "$WORK/sqlite" --strip-components=2 \
      "$SQLITE_CRATE/sqlite3/sqlite3.c" "$SQLITE_CRATE/sqlite3/sqlite3.h"
  fi
  local t; t=$(secs)
  # Compiled once, without LTO, reused by every variant (like libsqlite3.a in run.sh).
  cc -c -fPIC "${HARD[@]}" -ffunction-sections -fdata-sections "${SQLDEFS[@]}" \
    "$WORK/sqlite/sqlite3.c" -o "$B/sqlite3.o"
  record "$RES/build-times.json" "cpp_sqlite_object" "$(since "$t")"
  python3 - "$WORK/sqlite/sqlite3.h" "$RES/versions.json" <<'PY'
import json, re, sys
v = re.search(r'#define SQLITE_VERSION\s+"([^"]+)"', open(sys.argv[1]).read()).group(1)
json.dump({"libsqlite3-sys": "0.40.0", "sqlite": v}, open(sys.argv[2], "w"), indent=2)
PY
}

prepare() {
  mkdir -p "$B/src"
  cp "$HERE"/cpp/*.cpp "$HERE"/cpp/api.h "$B/src/"
  python3 - "$HERE/web/index.html" "$B/src/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
body = ",".join(str(b) for b in data)
open(sys.argv[2], "w").write(
    "// generated from web/index.html\n#pragma once\n"
    f"static const unsigned char index_html[] = {{{body}}};\n"
    f"static const unsigned long index_html_len = {len(data)};\n")
PY
}

PKGS="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"

build_profiles() {
  log "profiles (one LTO link per profile)"
  local cflags libs t; read -r -a cflags <<< "$(pkg-config --cflags $PKGS)"; read -r -a libs <<< "$(pkg-config --libs $PKGS)"
  for p in minimal standard full; do
    local srcs=("$B/src/core.cpp") extra=()
    for m in $(mods_of "$p"); do srcs+=("$B/src/mod_$m.cpp"); done
    [ "$p" = full ] && extra=("$B/sqlite3.o" -I"$WORK/sqlite" -lm)
    mkdir -p "$OUT/cpp-profile-$p"
    t=$(secs)
    c++ "${CXXSTD[@]}" "${HARD[@]}" -fPIE -pie -flto=auto -ffunction-sections -fdata-sections \
      "${cflags[@]}" -I"$WORK/sqlite" "${srcs[@]}" "${extra[@]}" "${libs[@]}" -ldl \
      "${LDHARD[@]}" -Wl,--gc-sections -o "$OUT/cpp-profile-$p/app"
    record "$RES/build-times.json" "cpp_profile_$p" "$(since "$t")"
  done
}

build_kit() {
  log "link kit (objects without LTO, linked with the system C++ driver)"
  local cflags libs t; read -r -a cflags <<< "$(pkg-config --cflags $PKGS)"; read -r -a libs <<< "$(pkg-config --libs $PKGS)"
  mkdir -p "$B/kit"
  t=$(secs)
  for s in core $(for m in $MODS_FULL; do echo "mod_$m"; done); do
    c++ -c "${CXXSTD[@]}" "${HARD[@]}" -fPIE -ffunction-sections -fdata-sections \
      "${cflags[@]}" -I"$WORK/sqlite" "$B/src/$s.cpp" -o "$B/kit/$s.o"
  done
  cp "$B/sqlite3.o" "$B/kit/sqlite3.o"
  record "$RES/build-times.json" "cpp_kit_objects" "$(since "$t")"
  for p in minimal standard full; do
    local objs=("$B/kit/core.o") extra=()
    for m in $(mods_of "$p"); do objs+=("$B/kit/mod_$m.o"); done
    [ "$p" = full ] && extra=("$B/kit/sqlite3.o" -lm)
    mkdir -p "$OUT/cpp-kit-$p"
    t=$(secs)
    c++ -pie "${objs[@]}" "${extra[@]}" "${libs[@]}" -ldl "${LDHARD[@]}" -Wl,--gc-sections -o "$OUT/cpp-kit-$p/app"
    record "$RES/build-times.json" "cpp_kit_link_$p" "$(since "$t")"
  done
}

build_dyn() {
  log "loadable modules (one shared library per module)"
  local cflags libs t; read -r -a cflags <<< "$(pkg-config --cflags $PKGS)"; read -r -a libs <<< "$(pkg-config --libs $PKGS)"
  mkdir -p "$B/dyn"
  for m in $MODS_FULL; do
    local extra=(); [ "$m" = sql ] && extra=("$B/sqlite3.o" -lm)
    t=$(secs)
    c++ -shared -fPIC "${CXXSTD[@]}" "${HARD[@]}" -flto=auto -fvisibility=hidden -ffunction-sections -fdata-sections \
      "${cflags[@]}" -I"$WORK/sqlite" "$B/src/mod_$m.cpp" "${extra[@]}" "${libs[@]}" \
      "${LDHARD[@]}" -Wl,--gc-sections -o "$B/dyn/libtureen_$m.so"
    record "$RES/build-times.json" "cpp_dyn_$m" "$(since "$t")"
  done
  for p in minimal standard full; do
    local d="$OUT/cpp-dyn-$p"; mkdir -p "$d/modules"
    cp "$OUT/cpp-profile-minimal/app" "$d/app"
    for m in $(mods_of "$p"); do cp "$B/dyn/libtureen_$m.so" "$d/modules/"; done
    mods_of "$p" | tr ' ' ',' > "$d/modules.list"
  done
}

checks() {
  log "hardening and section checks"
  python3 - "$OUT" "$B/kit" "$RES/checks.json" <<'PY'
import glob, io, json, lzma, os, subprocess, sys, tarfile
out, kit, dst = sys.argv[1:4]
def sh(*a): return subprocess.run(a, capture_output=True, text=True).stdout
res = {"binaries": {}}
for f in sorted(glob.glob(os.path.join(out, "cpp-*", "app")) + glob.glob(os.path.join(out, "cpp-dyn-full", "modules", "*.so"))):
    h, d, ph = sh("readelf", "-hW", f), sh("readelf", "-dW", f), sh("readelf", "-lW", f)
    syms = sh("readelf", "--dyn-syms", "-W", f)
    res["binaries"][os.path.relpath(f, out)] = {
        "pie_or_dyn": "DYN" in h, "relro": "GNU_RELRO" in ph, "bind_now": "BIND_NOW" in d or "NOW" in d,
        "nx_stack": "GNU_STACK" in ph and "RWE" not in ph, "fortify": "_chk@" in syms,
        "stack_protector": "__stack_chk_fail" in syms,
        "libstdcxx": "libstdc++" in d,
        "section_tureen_mods": "tureen_mods" in sh("readelf", "-SW", f),
    }
objs = sorted(glob.glob(os.path.join(kit, "*.o")))
bio = io.BytesIO()
with tarfile.open(fileobj=bio, mode="w") as t:
    for p in objs: t.add(p, arcname=os.path.basename(p))
res["kit"] = {"files": len(objs), "bytes": sum(os.path.getsize(p) for p in objs),
              "tar_xz": len(lzma.compress(bio.getvalue(), preset=9 | lzma.PRESET_EXTREME))}
json.dump(res, open(dst, "w"), indent=2)
core = ("pie_or_dyn", "relro", "bind_now", "nx_stack")
print(json.dumps(res["kit"]), sum(all(v[k] for k in core) for v in res["binaries"].values()), "of", len(res["binaries"]), "binaries are PIE/DYN with RELRO, BIND_NOW and NX")
PY
}

measure() {
  log "measure (runs=$RUNS)"
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$OUT" "$RES/measure.json" "$RUNS"
}

summary() {
  python3 - "$RES" <<'PY' | tee "$RES/SUMMARY.md"
import json, os, sys
R = sys.argv[1]
m = json.load(open(os.path.join(R, "measure.json")))
bt = json.load(open(os.path.join(R, "build-times.json")))
kb = lambda b: f"{b / 1024:.0f}"
print("# E4 C++ summary\n")
print("| Mechanism | Profile | Files | Raw KiB | xz KiB | Functional | Module init µs (median) | Spawn→exit ms (median) |")
print("|---|---|---:|---:|---:|---|---:|---:|")
order = ["minimal", "standard", "full"]
for name in sorted(m, key=lambda k: (m[k]["mechanism"], order.index(m[k]["profile"]))):
    r, i = m[name], m[name]["init"]
    init = f"{i['module_init_us']['median']:.0f}" if "module_init_us" in i else "error"
    wall = f"{i['wall_ms']['median']:.1f}" if "wall_ms" in i else "error"
    print(f"| {r['mechanism']} | {r['profile']} | {len(r['size']['files'])} | {kb(r['size']['bytes'])} | "
          f"{kb(r['size']['xz'])} | {'ok' if r['func']['ok'] else 'FAIL'} | {init} | {wall} |")
print("\nBuild and link times (s):\n")
for k, v in bt.items(): print(f"- {k}: {v}")
PY
}

mkdir -p "$WORK" "$RES"
case "${1:-all}" in
  all|quick)
    [ "${1:-all}" = quick ] && RUNS=3
    deps
    rm -rf "$B" "$OUT"; mkdir -p "$B" "$OUT"
    rm -f "$RES/build-times.json"
    prepare; sqlite_src; build_profiles; build_kit; build_dyn; checks; measure; summary
    log "done" ;;
  *) echo "usage: $0 [all|quick]" >&2; exit 2 ;;
esac
