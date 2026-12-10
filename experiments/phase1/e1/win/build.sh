#!/usr/bin/env bash
# E1 on Windows, part 1: cross-compile the prototypes (C, C++, Go, Zig, Rust) from a disposable
# Linux builder and record size and build cost. Startup, memory and IPC need a
# real Windows host and are NOT measured here.
# Target: x86_64 Windows, GNU ABI (mingw-w64) for all of them, so the comparison
# is like for like. The MSVC ABI (the P0 target) needs a Windows host or the
# MSVC SDK and is left for the real-host run.
# Usage: ./build.sh            (reuses WORK from ../run.sh when present)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
E1="$(dirname "$HERE")"
WORK="${WORK:-/var/tmp/tureen-e1}"
RES="${RES:-$E1/results/windows}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
WV2_VERSION="${WV2_VERSION:-}"   # empty: latest stable on nuget.org
GO_VERSION="${GO_VERSION:-}"     # empty: latest stable on go.dev
mkdir -p "$WORK" "$RES"

log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
dt() { python3 -c "print(round($2-$1,2))"; }

log "probe"
{
  echo "date: $(date -u +%FT%TZ)"
  uname -srm  # no hostname
  echo "cpus: $(nproc)"; free -m | head -2; df -h / | tail -1
  if [ -e /dev/kvm ]; then echo "kvm: present ($(ls -l /dev/kvm))"; else echo "kvm: absent"; fi
  echo "cpu virt flags (count): $(grep -cE '(vmx|svm)' /proc/cpuinfo || true)"
} | tee "$RES/probe.txt"

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64 curl ca-certificates xz-utils zstd unzip python3 >/dev/null
echo "mingw: $(x86_64-w64-mingw32-gcc --version | head -1)"

log "toolchains"
export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
  RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null
fi
"$CARGO_HOME/bin/rustup" target add x86_64-pc-windows-gnu >/dev/null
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
if [ ! -x "$WORK/go/bin/go" ]; then
  python3 - "$GO_VERSION" "$WORK" <<'PY'
import hashlib, json, sys, tarfile, urllib.request, platform, os
ver, work = sys.argv[1], sys.argv[2]
arch = {"x86_64": "amd64", "aarch64": "arm64"}[platform.machine()]
rels = json.load(urllib.request.urlopen("https://go.dev/dl/?mode=json"))
rel = next(r for r in rels if r["stable"] and (not ver or r["version"] == "go" + ver))
f = next(f for f in rel["files"] if f["os"] == "linux" and f["arch"] == arch and f["kind"] == "archive")
data = urllib.request.urlopen("https://go.dev/dl/" + f["filename"]).read()
if hashlib.sha256(data).hexdigest() != f["sha256"]:
    sys.exit("go tarball checksum mismatch")
open(os.path.join(work, "go.tar.gz"), "wb").write(data)
with tarfile.open(os.path.join(work, "go.tar.gz")) as t:
    t.extractall(work, filter="data")
PY
fi
GO="$WORK/go/bin/go"

log "WebView2 SDK (NuGet Microsoft.Web.WebView2)"
SDK="$WORK/wv2"; rm -rf "$SDK"; mkdir -p "$SDK"
python3 - "$SDK" "$WV2_VERSION" <<'PY'
import json, sys, urllib.request, zipfile, io, re
sdk, ver = sys.argv[1], sys.argv[2]
base = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2"
if not ver:
    vs = json.load(urllib.request.urlopen(f"{base}/index.json"))["versions"]
    ver = [v for v in vs if re.fullmatch(r"[0-9.]+", v)][-1]
data = urllib.request.urlopen(f"{base}/{ver}/microsoft.web.webview2.{ver}.nupkg").read()
z = zipfile.ZipFile(io.BytesIO(data))
for name, dest in [("build/native/include/WebView2.h", "WebView2.h"),
                   ("build/native/x64/WebView2Loader.dll", "WebView2Loader.dll"),
                   ("LICENSE.txt", "LICENSE.txt")]:
    open(f"{sdk}/{dest}", "wb").write(z.read(name))
open(f"{sdk}/version", "w").write(ver)
print("webview2 sdk", ver)
PY
# WebView2.h includes "EventToken.h". mingw-w64 ships it lowercase and Zig's
# bundled mingw headers lack it, so provide the single type it defines.
cat > "$SDK/EventToken.h" <<'H'
#ifndef TUREEN_EVENTTOKEN_H
#define TUREEN_EVENTTOKEN_H
typedef struct EventRegistrationToken { __int64 value; } EventRegistrationToken;
#endif
H

log "build"
B="$WORK/build-win"; rm -rf "$B"; mkdir -p "$B"
cp "$HERE"/*.c "$HERE"/*.h "$HERE"/main.cpp "$HERE"/main.zig "$E1/zig/src/tuned.zig" "$B/"
mkdir -p "$B/go"; cp "$E1"/go/main.go "$E1"/go/go.mod "$HERE"/tureen_pal.h "$E1/web/index.html" "$B/go/"
cp "$HERE/pal_win.c" "$B/go/pal_windows.c"
cp "$E1/web/index.html" "$B/index.html"
cp -r "$E1/rust" "$B/rust"; cp "$E1/web/index.html" "$B/rust/src/index.html"
python3 - "$B/index.html" "$B/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
open(sys.argv[2], "w").write("static const unsigned char index_html[] = {%s};\nstatic const unsigned int index_html_len = %d;\n" % (",".join(map(str, data)), len(data)))
PY
WINLIBS="-lole32 -lshlwapi -luser32"

# A: C floor (mingw-w64 gcc)
t0=$(secs)
x86_64-w64-mingw32-gcc -Os -s -w -I"$SDK" -o "$B/e1-c.exe" "$B/main.c" "$B/pal_win.c" $WINLIBS
t1=$(secs); ta=$(dt "$t0" "$t1")

# A': C++17 (mingw-w64 g++), C++ runtime linked statically so the .exe ships alone
t0=$(secs)
x86_64-w64-mingw32-gcc -Os -w -I"$SDK" -c -o "$B/pal_win.o" "$B/pal_win.c"
x86_64-w64-mingw32-g++ -std=c++17 -Os -s -fno-exceptions -fno-rtti -I"$SDK" -I"$B" -o "$B/e1-cpp.exe" "$B/main.cpp" "$B/pal_win.o" \
  -static-libstdc++ -static-libgcc $WINLIBS
t1=$(secs); tp=$(dt "$t0" "$t1")

# G: Go core + the same C shim through cgo (mingw-w64 gcc as the C compiler)
export GOCACHE="$WORK/go-cache-win" GOMODCACHE="$WORK/go-mod" GOFLAGS= GOTOOLCHAIN=local
rm -rf "$GOCACHE"
t0=$(secs)
(cd "$B/go" && GOOS=windows GOARCH=amd64 CGO_ENABLED=1 CC=x86_64-w64-mingw32-gcc CGO_CFLAGS="-Os -w -I$SDK" \
  "$GO" build -trimpath -ldflags="-s -w" -o "$B/e1-go.exe" .)
t1=$(secs); tg=$(dt "$t0" "$t1")

# C: Zig core + the same C shim, compiled and linked by Zig
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global-win" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local-win"
rm -rf "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"
t0=$(secs)
(cd "$B" && "$ZIG" build-exe main.zig -cflags -w -- pal_win.c -target x86_64-windows-gnu -O ReleaseSafe -fstrip \
  -lc -I"$SDK" -I"$B" $WINLIBS -femit-bin="$B/e1-zig-safe.exe")
t1=$(secs); tz=$(dt "$t0" "$t1")
(cd "$B" && "$ZIG" build-exe main.zig -cflags -w -- pal_win.c -target x86_64-windows-gnu -O ReleaseSmall -fstrip \
  -lc -I"$SDK" -I"$B" $WINLIBS -femit-bin="$B/e1-zig-small.exe")
rm -rf "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"
cp "$B/main.zig" "$B/main_tuned.zig"
printf '\npub const panic = @import("tuned.zig").panic;\npub const std_options = @import("tuned.zig").std_options;\n' >> "$B/main_tuned.zig"
t0=$(secs)
(cd "$B" && "$ZIG" build-exe main_tuned.zig -cflags -w -- pal_win.c -target x86_64-windows-gnu -O ReleaseSafe -fstrip \
  -lc -I"$SDK" -I"$B" $WINLIBS -femit-bin="$B/e1-zig-tuned.exe")
t1=$(secs); tt=$(dt "$t0" "$t1")

# R: Rust + wry/tao, x86_64-pc-windows-gnu
unset RUSTC_WRAPPER CARGO_BUILD_TARGET
export CARGO_TARGET_DIR="$B/rust/target"
export CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER=x86_64-w64-mingw32-gcc
T=x86_64-pc-windows-gnu
t0=$(secs); (cd "$B/rust" && "$CARGO_HOME/bin/cargo" fetch -q); t1=$(secs); tf=$(dt "$t0" "$t1")
t0=$(secs); (cd "$B/rust" && "$CARGO_HOME/bin/cargo" build -q --release --offline --target "$T"); t1=$(secs); tr=$(dt "$t0" "$t1")
cp "$CARGO_TARGET_DIR/$T/release/tureen-e1.exe" "$B/e1-rust.exe"

python3 - "$B" "$SDK" "$RES/build.json" "$ta" "$tz" "$tf" "$tr" "$tp" "$tg" "$tt" "$GO" <<'PY'
import json, os, re, subprocess, sys
B, SDK, out, GO = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[11]
ta, tz, tf, tr, tp, tg, tt = map(float, sys.argv[4:11])
def comp(p, tool, *a): return len(subprocess.run([tool, *a, "-c", p], capture_output=True, check=True).stdout)
def du(p): return int(subprocess.run(["du", "-sb", p], capture_output=True, text=True).stdout.split()[0])
def imports(p):
    o = subprocess.run(["x86_64-w64-mingw32-objdump", "-p", p], capture_output=True, text=True).stdout
    return sorted(set(re.findall(r"DLL Name: (\S+)", o)))
lock = open(os.path.join(B, "rust/Cargo.lock")).read()
def ver(n):
    m = re.search(r'name = "%s"\nversion = "([^"]+)"' % n, lock); return m.group(1) if m else None
loader = os.path.join(SDK, "WebView2Loader.dll")
res = {"webview2_sdk": open(os.path.join(SDK, "version")).read().strip(),
       "WebView2Loader.dll": {"bytes": os.path.getsize(loader), "xz": comp(loader, "xz", "-9e")}}
bins = {"A_c": ("e1-c.exe", ta), "A2_cpp": ("e1-cpp.exe", tp), "G_go": ("e1-go.exe", tg), "C_zig_safe": ("e1-zig-safe.exe", tz), "C_zig_small": ("e1-zig-small.exe", None), "C_zig_tuned": ("e1-zig-tuned.exe", tt), "R_rust": ("e1-rust.exe", tr)}
for k, (f, t) in bins.items():
    p = os.path.join(B, f)
    res[k] = {"bytes": os.path.getsize(p), "xz": comp(p, "xz", "-9e"), "zstd19": comp(p, "zstd", "-19", "-q"),
              "clean_build_s": t, "imports": imports(p)}
res["G_go"]["version"] = subprocess.run([GO, "version"], capture_output=True, text=True).stdout.strip()
res["A2_cpp"]["version"] = subprocess.run(["x86_64-w64-mingw32-g++", "--version"], capture_output=True, text=True).stdout.splitlines()[0]
res["R_rust"].update({"fetch_s": tf, "target_dir_bytes": du(os.path.join(B, "rust/target")),
                      "crate_count": lock.count("[[package]]"), "versions": {"wry": ver("wry"), "tao": ver("tao"), "webview2-com": ver("webview2-com")}})
json.dump(res, open(out, "w"), indent=2)
print(json.dumps(res, indent=2))
PY
mkdir -p "$RES/bin"; cp "$B"/*.exe "$RES/bin/"
log "done"
