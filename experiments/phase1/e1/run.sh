#!/usr/bin/env bash
# E1 on Linux: build the C floor (A), C++ (A'), Go (G), Zig (C) and Rust (R)
# prototypes from a clean state, then measure size, build cost, startup,
# memory and IPC.
# Intended for a disposable Linux builder (Ubuntu/Debian, sudo available).
# Usage: ./run.sh probe | deps | all
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e1}"  # not the job dir: it may be a small tmpfs
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
GO_VERSION="${GO_VERSION:-}"     # empty: latest stable on go.dev
RUNS="${RUNS:-30}"
mkdir -p "$WORK" "$RES"

log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
rustc_host() { "$CARGO_HOME/bin/rustc" -vV | sed -n "s/^host: //p"; }
dsize() { du -sb "$1" 2>/dev/null | cut -f1; }

probe() {
  log "probe"
  {
    echo "date: $(date -u +%FT%TZ)"
    uname -srm  # no hostname
    grep -E '^(PRETTY_NAME|VERSION_ID)=' /etc/os-release || true
    echo "cpus: $(nproc)"; free -m | head -2; df -h "$HERE" "$WORK" / | tail -n +2
    sudo -n true 2>/dev/null && echo "sudo: yes" || echo "sudo: no"
    apt-cache policy libwebkit2gtk-4.1-dev 2>/dev/null | head -3 || echo "apt: unavailable"
    for t in cc gcc clang python3 curl xz zstd xvfb-run pkg-config; do
      printf '%s: %s\n' "$t" "$(command -v "$t" || echo missing)"
    done
  } | tee "$RES/probe.txt"
}

deps() {
  log "system dependencies"
  local before after
  before=$(df -B1 --output=used / | tail -1)
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    libwebkit2gtk-4.1-dev build-essential g++ pkg-config curl ca-certificates xz-utils zstd \
    xvfb xauth python3 >/dev/null
  after=$(df -B1 --output=used / | tail -1)
  echo "{\"system_deps_bytes\": $((after - before)), \"webkitgtk\": \"$(pkg-config --modversion webkit2gtk-4.1)\"}" \
    | tee "$RES/deps.json"
}

toolchains() {
  log "toolchains"
  local t0 t1
  # Rust: minimal profile in an isolated RUSTUP_HOME/CARGO_HOME so its size is measurable.
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  t0=$(secs)
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
  RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null
  t1=$(secs)
  local rust_bytes; rust_bytes=$(( $(dsize "$RUSTUP_HOME") + $(dsize "$CARGO_HOME") ))
  # Zig: official tarball, checksum verified against the release index.
  t0z=$(secs)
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
  t1z=$(secs)
  # Go: official tarball, checksum verified against the release index.
  t0g=$(secs)
  python3 - "$GO_VERSION" "$WORK" <<'PY2'
import hashlib, json, sys, tarfile, urllib.request, platform, os
ver, work = sys.argv[1], sys.argv[2]
arch = {"x86_64": "amd64", "aarch64": "arm64"}[platform.machine()]
rels = json.load(urllib.request.urlopen("https://go.dev/dl/?mode=json"))
rel = next(r for r in rels if r["stable"] and (not ver or r["version"] == "go" + ver))
f = next(f for f in rel["files"] if f["os"] == "linux" and f["arch"] == arch and f["kind"] == "archive")
data = urllib.request.urlopen("https://go.dev/dl/" + f["filename"]).read()
if hashlib.sha256(data).hexdigest() != f["sha256"]:
    sys.exit("go tarball checksum mismatch")
path = os.path.join(work, "go.tar.gz")
open(path, "wb").write(data)
with tarfile.open(path) as t:
    t.extractall(work, filter="data")
PY2
  t1g=$(secs)
  ZIG="$(find "$WORK/zig" -maxdepth 2 -name zig -type f | head -1)"
  echo "$ZIG" > "$WORK/zig.path"
  python3 - "$RES/toolchains.json" <<PY
import json, sys
json.dump({
  "rust": {"version": "$("$CARGO_HOME/bin/rustc" -V)", "install_s": round($t1 - $t0, 1), "bytes": $rust_bytes},
  "zig": {"version": "$("$ZIG" version)", "install_s": round($t1z - $t0z, 1), "bytes": $(dsize "$(dirname "$ZIG")")},
  "go": {"version": "$("$WORK/go/bin/go" version)", "install_s": round($t1g - $t0g, 1), "bytes": $(dsize "$WORK/go")},
  "cc": "$(cc --version | head -1)",
  "c++": "$(c++ --version | head -1)"
}, open(sys.argv[1], "w"), indent=2)
PY
  cat "$RES/toolchains.json"
}

build() {
  log "build"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  # The builder may define a shared target dir or build wrappers; isolate them.
  unset RUSTC_WRAPPER CARGO_BUILD_TARGET
  export CARGO_TARGET_DIR="$WORK/build/rust/target"
  echo "cargo env: $(env | grep -E '^(CARGO|RUST)' | cut -d= -f1 | tr '\n' ' ')"
  local ZIG; ZIG="$(cat "$WORK/zig.path")"
  local B="$WORK/build"; rm -rf "$B"; mkdir -p "$B"
  cp -r "$HERE/c" "$HERE/cpp" "$HERE/go" "$HERE/zig" "$HERE/rust" "$B/"
  cp "$HERE/win/tureen_pal.h" "$B/go/"
  cp "$HERE/web/index.html" "$B/go/index.html"
  cp "$HERE/web/index.html" "$B/zig/src/index.html"
  cp "$HERE/web/index.html" "$B/rust/src/index.html"
  python3 - "$HERE/web/index.html" "$B/c/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
body = ",".join(str(b) for b in data)
open(sys.argv[2], "w").write(f"static const unsigned char index_html[] = {{{body}}};\nstatic const unsigned int index_html_len = {len(data)};\n")
PY
  cp "$B/c/index_html.h" "$B/cpp/"
  local libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"
  local t0 t1 ta tz tr tp tg tt

  # A: C floor
  t0=$(secs)
  cc -Os -s -o "$B/e1-c" "$B/c/main.c" $(pkg-config --cflags --libs $libs)
  t1=$(secs); ta=$(python3 -c "print(round($t1-$t0,2))")

  # A': C++17 on the same C API; libstdc++ linked dynamically (system library)
  t0=$(secs)
  c++ -std=c++17 -Os -s -fno-exceptions -fno-rtti -o "$B/e1-cpp" "$B/cpp/main.cpp" $(pkg-config --cflags --libs $libs)
  t1=$(secs); tp=$(python3 -c "print(round($t1-$t0,2))")

  # G: Go core over a C platform layer (cgo). Fresh build and module caches.
  export GOCACHE="$WORK/go-cache" GOMODCACHE="$WORK/go-mod" GOFLAGS= GOTOOLCHAIN=local
  rm -rf "$GOCACHE"
  t0=$(secs)
  (cd "$B/go" && "$WORK/go/bin/go" build -trimpath -ldflags="-s -w" -o "$B/e1-go" .)
  t1=$(secs); tg=$(python3 -c "print(round($t1-$t0,2))")

  # C: Zig, ReleaseSafe (planned release mode) and ReleaseSmall (reference)
  local L; L=$(pkg-config --libs-only-l $libs)
  local LP; LP=$(pkg-config --libs-only-L $libs)
  local multi; multi="/usr/lib/$(gcc -dumpmachine)"
  export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
  t0=$(secs)
  (cd "$B/zig" && "$ZIG" build-exe src/main.zig -O ReleaseSafe -fstrip -lc -L"$multi" $LP $L -femit-bin="$B/e1-zig-safe")
  t1=$(secs); tz=$(python3 -c "print(round($t1-$t0,2))")
  (cd "$B/zig" && "$ZIG" build-exe src/main.zig -O ReleaseSmall -fstrip -lc -L"$multi" $LP $L -femit-bin="$B/e1-zig-small")
  # C, tuned: ReleaseSafe with the small panic handler and no signal stack (zig/src/tuned.zig)
  mkdir -p "$B/zig-tuned"; cp "$B/zig/src/"*.zig "$B/zig/src/index.html" "$B/zig-tuned/"
  printf '\npub const panic = @import("tuned.zig").panic;\npub const std_options = @import("tuned.zig").std_options;\n' >> "$B/zig-tuned/main.zig"
  rm -rf "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"
  t0=$(secs)
  (cd "$B/zig-tuned" && "$ZIG" build-exe main.zig -O ReleaseSafe -fstrip -lc -L"$multi" $LP $L -femit-bin="$B/e1-zig-tuned")
  t1=$(secs); tt=$(python3 -c "print(round($t1-$t0,2))")

  # R: Rust + wry/tao. Fetch is timed separately from compilation.
  t0=$(secs); (cd "$B/rust" && "$CARGO_HOME/bin/cargo" fetch -q --target "$(rustc_host)"); t1=$(secs)
  local tf; tf=$(python3 -c "print(round($t1-$t0,2))")
  t0=$(secs); (cd "$B/rust" && "$CARGO_HOME/bin/cargo" build -q --release --offline); t1=$(secs)
  tr=$(python3 -c "print(round($t1-$t0,2))")
  cp "$B/rust/target/release/tureen-e1" "$B/e1-rust"

  python3 - "$B" "$RES/build.json" "$ta" "$tz" "$tf" "$tr" "$tp" "$tg" "$tt" <<'PY'
import json, os, subprocess, sys, re
B, out, ta, tz, tf, tr, tp, tg, tt = sys.argv[1], sys.argv[2], *map(float, sys.argv[3:])
def comp(path, tool, *args):
    return len(subprocess.run([tool, *args, "-c", path], capture_output=True, check=True).stdout)
def du(p):
    return int(subprocess.run(["du", "-sb", p], capture_output=True, text=True).stdout.split()[0])
def loc(*files):
    return sum(sum(1 for l in open(f) if l.strip() and not l.strip().startswith(("//", "#", "/*", "*"))) for f in files)
lock = open(os.path.join(B, "rust/Cargo.lock")).read()
def ver(name):
    m = re.search(r'name = "%s"\nversion = "([^"]+)"' % name, lock)
    return m.group(1) if m else None
bins = {"A_c": ("e1-c", ta), "A2_cpp": ("e1-cpp", tp), "G_go": ("e1-go", tg), "C_zig_safe": ("e1-zig-safe", tz), "C_zig_small": ("e1-zig-small", None), "C_zig_tuned": ("e1-zig-tuned", tt), "R_rust": ("e1-rust", tr)}
res = {}
for k, (f, t) in bins.items():
    p = os.path.join(B, f)
    tls = [l.split()[5] for l in subprocess.run(["readelf", "-lW", p], capture_output=True, text=True).stdout.splitlines() if l.split()[:1] == ["TLS"]]
    res[k] = {"bytes": os.path.getsize(p), "xz": comp(p, "xz", "-9e"), "zstd19": comp(p, "zstd", "-19", "-q"), "clean_build_s": t,
              "tls_memsz": tls[0] if tls else None}
res["R_rust"]["fetch_s"] = tf
res["R_rust"]["target_dir_bytes"] = du(os.path.join(B, "rust/target"))
res["R_rust"]["crate_count"] = lock.count("[[package]]")
res["R_rust"]["versions"] = {"wry": ver("wry"), "tao": ver("tao")}
res["loc"] = {"A_c": loc(os.path.join(B, "c/main.c")), "A2_cpp": loc(os.path.join(B, "cpp/main.cpp")),
              "G_go": loc(os.path.join(B, "go/main.go"), os.path.join(B, "go/pal_linux.c")), "C_zig": loc(os.path.join(B, "zig/src/main.zig")), "R_rust": loc(os.path.join(B, "rust/src/main.rs"))}
res["linked_libs"] = {k: subprocess.run(["sh", "-c", f"ldd {os.path.join(B, f)} | wc -l"], capture_output=True, text=True).stdout.strip() for k, (f, _) in bins.items()}
json.dump(res, open(out, "w"), indent=2)
print(json.dumps(res, indent=2))
PY
}

measure() {
  log "measure (runs=$RUNS)"
  local B="$WORK/build"
  for b in e1-c e1-cpp e1-go e1-zig-safe e1-zig-small e1-zig-tuned e1-rust; do
    xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$B/$b" "$RUNS" | tee "$RES/measure-$b.json"
  done
}

summary() {
  log "summary"
  python3 - "$RES" <<'PY'
import json, os, sys
R = sys.argv[1]
b = json.load(open(os.path.join(R, "build.json")))
rows = [("A_c", "e1-c"), ("A2_cpp", "e1-cpp"), ("G_go", "e1-go"), ("C_zig_safe", "e1-zig-safe"), ("C_zig_small", "e1-zig-small"), ("C_zig_tuned", "e1-zig-tuned"), ("R_rust", "e1-rust")]
lines = ["| Impl | Binary KiB | xz KiB | Clean build s | Startup median ms | Startup p95 ms | PSS median MB | IPC mean us | IPC p99 batch us |",
         "|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
f = lambda x, k="median": "n/a" if not x else f"{x[k]:.1f}"
for k, m in rows:
    mm = json.load(open(os.path.join(R, f"measure-{m}.json")))
    x = b[k]
    lines.append(f"| {k} | {x['bytes']/1024:.0f} | {x['xz']/1024:.0f} | {x['clean_build_s'] if x['clean_build_s'] is not None else 'n/a'} | "
                 f"{f(mm['startup_ms'])} | {f(mm['startup_ms'], 'p95')} | {f(mm['pss_mb'])} | {f(mm['ipc_mean_us'])} | {f(mm['ipc_p99_us'])} |")
open(os.path.join(R, "SUMMARY.md"), "w").write("# E1 Linux results\n\n" + "\n".join(lines) + "\n")
print("\n".join(lines))
PY
}

case "${1:-all}" in
  probe) probe ;;
  deps) probe; deps ;;
  all) probe; deps; toolchains; build; measure; summary ;;
  *) echo "usage: $0 probe|deps|all" >&2; exit 2 ;;
esac
