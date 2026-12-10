#!/usr/bin/env bash
# E4 on Linux: module selection by profiles, link kit and loadable modules,
# for candidates C (Zig) and R (Rust + wry/tao). Builds every variant, then
# checks each one with the same page and measures size and module init time.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e4}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
RUNS="${RUNS:-30}"
B="$WORK/build"; OUT="$WORK/out"
mkdir -p "$WORK" "$RES"

log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
since() { python3 -c "import time;print(round(time.monotonic()-$1,2))"; }

MODS_STANDARD="fs clipboard dialog shell notification menu"
MODS_FULL="$MODS_STANDARD store process sql"
mods_of() { case "$1" in minimal) echo "" ;; standard) echo "$MODS_STANDARD" ;; full) echo "$MODS_FULL" ;; esac; }

deps() {
  log "system dependencies"
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    libwebkit2gtk-4.1-dev build-essential pkg-config curl ca-certificates xz-utils \
    xvfb xauth python3 >/dev/null
  {
    echo "date: $(date -u +%FT%TZ)"
    uname -sr | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/'
    grep -E '^PRETTY_NAME=' /etc/os-release || true
    echo "cpus: $(nproc)"; free -m | sed -n 2p
    echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
    echo "gtk3: $(pkg-config --modversion gtk+-3.0)"
    echo "cc: $(cc --version | head -1)"
    echo "ld: $(ld --version | head -1)"
  } | tee "$RES/probe.txt"
}

toolchains() {
  log "toolchains"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
    sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null
  fi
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
  echo "rust: $("$CARGO_HOME/bin/rustc" -V)"; echo "zig: $("$(cat "$WORK/zig.path")" version)"
}

record() { # record <json-file> <key> <value-json>
  python3 - "$@" <<'PY'
import json, os, sys
f, k, v = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
d = json.load(open(f)) if os.path.exists(f) else {}
d[k] = v
json.dump(d, open(f, "w"), indent=2)
PY
}

build_rust() {
  log "build R (Rust)"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  unset RUSTC_WRAPPER CARGO_BUILD_TARGET
  export CARGO_TARGET_DIR="$B/rust/target"
  local C="$CARGO_HOME/bin/cargo" R="$B/rust" T="$B/rust/target" t
  cp "$HERE/web/index.html" "$R/core/src/index.html"
  local host; host="$("$CARGO_HOME/bin/rustc" -vV | sed -n 's/^host: //p')"
  (cd "$R" && "$C" fetch -q --target "$host")
  # Profiles: one LTO build per profile. The first one compiles all dependencies.
  for p in minimal standard full; do
    local feat=(); [ "$p" != minimal ] && feat=(--features "$p")
    t=$(secs); (cd "$R" && "$C" build -q --offline --release -p tureen-e4-core "${feat[@]}"); 
    record "$RES/build-times.json" "rust_profile_$p" "$(since "$t")"
    mkdir -p "$OUT/rust-profile-$p"; cp "$T/release/tureen-e4-core" "$OUT/rust-profile-$p/app"
  done
  # Loadable modules: each module as a cdylib, plus the minimal core.
  mkdir -p "$B/rust-dyn"
  for m in $MODS_FULL; do
    t=$(secs); (cd "$R" && "$C" rustc -q --offline --release -p "tureen-mod-$m" --crate-type cdylib)
    record "$RES/build-times.json" "rust_dyn_$m" "$(since "$t")"
    cp "$T/release/libtureen_mod_$m.so" "$B/rust-dyn/libtureen_$m.so"
  done
  # Link kit: build once without LTO, keep the objects, record the link line.
  # At opt-level "s" rustc shares generic instantiations between crates, so
  # the core would need symbols that live in module crates left out of a
  # profile. The kit build turns sharing off; on a stable compiler that needs
  # RUSTC_BOOTSTRAP=1 (an unstable flag, recorded in RESULTS).
  t=$(secs)
  (cd "$R" && RUSTC_BOOTSTRAP=1 RUSTFLAGS="-Zshare-generics=no" "$C" rustc -q --offline --profile kit -p tureen-e4-core --features full -- \
     -C save-temps --print link-args) > "$B/rust-kit-link.txt"
  record "$RES/build-times.json" "rust_kit_build" "$(since "$t")"
  # SQLite archive compiled by libsqlite3-sys, reused by the Zig sql module.
  find "$T/release/build" -name 'libsqlite3.a' > "$B/sqlite.all" || true
  head -1 "$B/sqlite.all" > "$B/sqlite.path"
  if [ ! -s "$B/sqlite.path" ]; then
    echo "libsqlite3.a not found; static archives under release/build:"; find "$T/release/build" -name '*.a' | head; exit 1
  fi
  local lock="$R/Cargo.lock"
  python3 - "$lock" "$RES/versions.json" <<'PY'
import json, re, sys
lock = open(sys.argv[1]).read()
def ver(n):
    m = re.search(r'name = "%s"\nversion = "([^"]+)"' % re.escape(n), lock)
    return m.group(1) if m else None
json.dump({n: ver(n) for n in ["wry", "tao", "gtk", "glib", "gio", "rusqlite", "libsqlite3-sys", "serde_json"]}
          | {"crates": lock.count("[[package]]")}, open(sys.argv[2], "w"), indent=2)
PY
}

link_rust_kit() {
  log "link kit R"
  for p in minimal standard full; do
    mkdir -p "$OUT/rust-kit-$p"
    python3 "$HERE/kit_link.py" "$B/rust-kit-link.txt" "$B/rust-kit-objs" "$OUT/rust-kit-$p/app" \
      "$RES/kit-rust-$p.json" $(mods_of "$p")
  done
}

build_zig() {
  log "build C (Zig)"
  local ZIG; ZIG="$(cat "$WORK/zig.path")"
  export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
  local Z="$B/zig" libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1" t
  cp "$HERE/web/index.html" "$Z/index.html"
  local multi="/usr/lib/$(gcc -dumpmachine)"
  local L=(-lc -L"$multi" $(pkg-config --libs-only-L $libs) $(pkg-config --libs-only-l $libs))
  local SQL; SQL="$(cat "$B/sqlite.path")"
  local SQLLIBS=("$SQL" -lm)
  zmods() { local s=""; for m in $1; do s="$s _ = @import(\"mod_$m.zig\");"; done; echo "$s"; }
  # Profiles: one compilation unit per profile. Each Zig module entry also
  # puts a pointer in a retained section, so lld keeps the entries while it
  # collects unused sections (see the comment in the module files).
  for p in minimal standard full; do
    printf 'pub const main = @import("core.zig").main;\ncomptime {%s }\n' "$(zmods "$(mods_of "$p")")" > "$Z/profile_$p.zig"
    local extra=(); [ "$p" = full ] && extra=("${SQLLIBS[@]}")
    t=$(secs)
    (cd "$Z" && "$ZIG" build-exe "profile_$p.zig" -O ReleaseSafe -fstrip "${L[@]}" "${extra[@]}" -femit-bin="$Z/app-$p")
    record "$RES/build-times.json" "zig_profile_$p" "$(since "$t")"
    mkdir -p "$OUT/zig-profile-$p"; cp "$Z/app-$p" "$OUT/zig-profile-$p/app"
  done
  # Link kit: one object per module plus the core object. Position-independent
  # (the system linker makes PIE) and without stack probes, which call
  # __zig_probe_stack from Zig's compiler-rt; a non-Zig linker does not have it.
  mkdir -p "$B/zig-kit"
  printf 'comptime { _ = @import("core.zig"); }\n' > "$Z/kit_core.zig"
  t=$(secs)
  (cd "$Z" && "$ZIG" build-obj kit_core.zig -O ReleaseSafe -fstrip -fPIC -fno-stack-check -ffunction-sections -fdata-sections -femit-bin="$B/zig-kit/core.o")
  for m in $MODS_FULL; do
    (cd "$Z" && "$ZIG" build-obj "mod_$m.zig" -O ReleaseSafe -fstrip -fPIC -fno-stack-check -ffunction-sections -fdata-sections -femit-bin="$B/zig-kit/mod_$m.o")
  done
  record "$RES/build-times.json" "zig_kit_objects" "$(since "$t")"
  # Loadable modules: one shared library per module.
  mkdir -p "$B/zig-dyn"
  for m in $MODS_FULL; do
    local extra=(); [ "$m" = sql ] && extra=("${SQLLIBS[@]}")
    t=$(secs)
    (cd "$Z" && "$ZIG" build-lib "mod_$m.zig" -dynamic -O ReleaseSafe -fstrip "${L[@]}" "${extra[@]}" -femit-bin="$B/zig-dyn/libtureen_$m.so")
    record "$RES/build-times.json" "zig_dyn_$m" "$(since "$t")"
  done
  echo "${L[*]}" > "$B/zig-libs.txt"
}

link_zig_kit() {
  log "link kit C"
  local ZIG; ZIG="$(cat "$WORK/zig.path")"
  local L; read -r -a L < "$B/zig-libs.txt"
  local SQL; SQL="$(cat "$B/sqlite.path")"
  for p in minimal standard full; do
    local objs=("$B/zig-kit/core.o") extra=()
    for m in $(mods_of "$p"); do objs+=("$B/zig-kit/mod_$m.o"); done
    [ "$p" = full ] && extra=("$SQL" -lm)
    mkdir -p "$OUT/zig-kit-$p"
    # Linker A: zig cc (ships its own lld and compiler-rt).
    local t; t=$(secs)
    "$ZIG" cc -o "$OUT/zig-kit-$p/app" "${objs[@]}" "${extra[@]}" "${L[@]}" -Wl,--gc-sections -s
    record "$RES/build-times.json" "zig_kit_link_zigcc_$p" "$(since "$t")"
    # Linker B: the system C compiler driver (GNU ld), to see what the objects need.
    local Lsys=() x; for x in "${L[@]}"; do [ "$x" = -lc ] || Lsys+=("$x"); done
    t=$(secs)
    if cc -o "$B/zig-kit/app-cc-$p" "${objs[@]}" "${extra[@]}" "${Lsys[@]}" -Wl,--gc-sections -s 2> "$B/zig-kit/cc-$p.log"; then
      record "$RES/build-times.json" "zig_kit_link_cc_$p" "$(since "$t")"
      mkdir -p "$OUT/zig-kitcc-$p"; cp "$B/zig-kit/app-cc-$p" "$OUT/zig-kitcc-$p/app"
    else
      record "$RES/build-times.json" "zig_kit_link_cc_$p" "\"failed\""
      # Keep the first errors, with builder paths removed.
      grep -v '^ *$' "$B/zig-kit/cc-$p.log" | head -40 | sed -E "s#$B/##g; s#$WORK/##g; s#/[^ :]*/##g" > "$RES/zig-kit-cc-$p.log" || true
    fi
  done
}

assemble_dyn() {
  log "assemble loadable variants"
  for lang in rust zig; do
    for p in minimal standard full; do
      local d="$OUT/$lang-dyn-$p"; mkdir -p "$d/modules"
      cp "$OUT/$lang-profile-minimal/app" "$d/app"
      for m in $(mods_of "$p"); do cp "$B/$lang-dyn/libtureen_$m.so" "$d/modules/"; done
      echo "$(mods_of "$p" | tr ' ' ',')" > "$d/modules.list"
    done
  done
}

kit_sizes() {
  log "kit sizes"
  python3 - "$B" "$RES/kit-contents.json" <<'PY'
import glob, json, os, shlex, subprocess, sys, tarfile, io, lzma
B, out = sys.argv[1], sys.argv[2]
def xz_of(paths):
    bio = io.BytesIO()
    with tarfile.open(fileobj=bio, mode="w") as t:
        for p in paths:
            t.add(p, arcname=os.path.basename(p))
    return len(lzma.compress(bio.getvalue(), preset=9 | lzma.PRESET_EXTREME))
res = {}
zig = sorted(glob.glob(os.path.join(B, "zig-kit", "*.o"))) + [open(os.path.join(B, "sqlite.path")).read().strip()]
res["zig"] = {"files": len(zig), "bytes": sum(os.path.getsize(p) for p in zig), "tar_xz": xz_of(zig)}
line = open(os.path.join(B, "rust-kit-link.txt")).read()
toks = shlex.split(line[line.index('"'):]) if '"' in line else shlex.split(line)
files = [t for t in toks if os.path.isfile(t) and (t.endswith(".rlib") or t.endswith(".o") or t.endswith(".a")) and not t.endswith("symbols.o")]
res["rust"] = {"files": len(files), "bytes": sum(os.path.getsize(p) for p in files), "tar_xz": xz_of(files)}
def dpkg(*names):
    r = subprocess.run(["dpkg-query", "-Wf", "${Package} ${Installed-Size}\n", *names], capture_output=True, text=True)
    return {l.split()[0]: int(l.split()[1]) * 1024 for l in r.stdout.splitlines() if l.strip()}
res["system_linker_packages_bytes"] = dpkg("binutils", "binutils-x86-64-linux-gnu", "gcc-14", "gcc-14-x86-64-linux-gnu", "libc6-dev", "libgcc-14-dev")
res["zig_tarball_bytes"] = os.path.getsize(os.path.join(os.path.dirname(B), "zig.tar.xz"))
json.dump(res, open(out, "w"), indent=2)
print(json.dumps(res, indent=2))
PY
}

measure() {
  log "measure (runs=$RUNS)"
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$OUT" "$RES/measure.json" "$RUNS"
}

case "${1:-all}" in
  all)
    deps; toolchains
    rm -rf "$B" "$OUT"; mkdir -p "$B" "$OUT"
    cp -r "$HERE/rust" "$HERE/zig" "$B/"
    rm -f "$RES/build-times.json"
    build_rust; link_rust_kit; build_zig; link_zig_kit; assemble_dyn; kit_sizes; measure
    python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
    log "done" ;;
  *) echo "usage: $0 [all]" >&2; exit 2 ;;
esac
