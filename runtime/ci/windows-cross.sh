#!/usr/bin/env bash
# Windows builds from a disposable Linux builder, with two toolchains:
#   msvc:  clang-cl + lld-link against Microsoft's headers and libraries
#          (msvc-wine), static WebView2 loader. This is the release ABI
#          (ADR 0004).
#   mingw: mingw-w64 GCC, a second compiler for portability and warnings.
# For each: build core, WebView2 PAL and apps; check PE hardening bits; run
# the core unit tests under Wine. The apps are not run: WebView2 does not
# work under Wine. Running them needs a real Windows host.
# Usage: TOOLCHAINS="msvc mingw" RES=dir ci/windows-cross.sh
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(dirname "$HERE")"
WORK="${WORK:-/var/tmp/tureen-runtime-win}"
RES="${RES:-$WORK/results}"
WV2_VERSION="${WV2_VERSION:-1.0.4370.26}"
TOOLCHAINS="${TOOLCHAINS:-msvc mingw}"
CLANG_VERSION="${CLANG_VERSION:-22}"  # the MSVC STL needs a recent Clang
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }
has() { [[ " $TOOLCHAINS " == *" $1 "* ]]; }
export WINEPREFIX="$WORK/wine" WINEDEBUG="-all" WINEDLLOVERRIDES="mscoree,mshtml="

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  g++-mingw-w64-x86-64-posix gcc-mingw-w64-x86-64-posix cmake ninja-build wine wine64 python3 \
  ca-certificates curl git msitools python3-jsonschema minisign libssl-dev zlib1g-dev build-essential >/dev/null
{
  echo "date: $(date -u +%FT%TZ)"
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cmake: $(cmake --version | head -1)"
  echo "wine: $(wine --version)"
} > "$RES/probe.txt"
wineboot -i >/dev/null 2>&1 || true
wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\AeDebug' /v Debugger /d '' /f >/dev/null 2>&1 || true

log "WebView2 SDK (NuGet Microsoft.Web.WebView2)"
SDK="$WORK/wv2"; rm -rf "$SDK"; mkdir -p "$SDK"
python3 - "$SDK" "$WV2_VERSION" <<'PY'
import hashlib, sys, urllib.request, zipfile, io
sdk, ver = sys.argv[1], sys.argv[2]
base = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2"
data = urllib.request.urlopen(f"{base}/{ver}/microsoft.web.webview2.{ver}.nupkg").read()
if ver == "1.0.4370.26" and hashlib.sha256(data).hexdigest() != "1c0dacac84b70109b3fd42f90c53a0ba942abc3a87590d7a4e0ccd86e4a06cf4":
    sys.exit("WebView2 SDK digest mismatch")
z = zipfile.ZipFile(io.BytesIO(data))
for name, dest in [("build/native/include/WebView2.h", "WebView2.h"),
                   ("build/native/x64/WebView2Loader.dll", "WebView2Loader.dll"),
                   ("build/native/x64/WebView2LoaderStatic.lib", "WebView2LoaderStatic.lib")]:
    open(f"{sdk}/{dest}", "wb").write(z.read(name))
open(f"{sdk}/version", "w").write(ver)
print("webview2 sdk", ver)
PY
echo "webview2 sdk: $(cat "$SDK/version")" >> "$RES/probe.txt"

# pe_flags DIR: DllCharacteristics hardening bits of each app executable.
pe_flags() {
  python3 - "$1" <<'PY'
import struct, sys, glob, os
bits = ((0x20, "HIGH_ENTROPY_VA"), (0x40, "DYNAMIC_BASE"), (0x100, "NX_COMPAT"), (0x4000, "GUARD_CF"))
for path in sorted(glob.glob(sys.argv[1] + "/tureen*.exe")):
    d = open(path, "rb").read()
    opt = struct.unpack_from("<I", d, 0x3C)[0] + 24
    chars = struct.unpack_from("<H", d, opt + 70)[0]
    print(os.path.basename(path), " ".join(n for b, n in bits if chars & b))
PY
}

# build_and_test NAME STRIP CMAKE_ARGS...
build_and_test() {
  local name="$1" strip="$2"; shift 2
  local B="$WORK/build-$name"
  rm -rf "$B"
  cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_PAL=win \
    -DTUREEN_WEBVIEW2_DIR="$SDK" "$@" >"$WORK/configure-$name.log" 2>&1 \
    || { sed "s|$SRC/||g; s|$WORK/|<work>/|g" "$WORK/configure-$name.log" | tail -60; exit 1; }
  cmake --build "$B" >"$WORK/build-$name.log" 2>&1 \
    || { sed "s|$SRC/||g; s|$WORK/|<work>/|g" "$WORK/build-$name.log" | grep -v '^\[' | tail -80; exit 1; }
  grep -E "warning" "$WORK/build-$name.log" | grep -v '^\[' | sed "s|$SRC/||g; s|$WORK/|<work>/|g" \
    | sort -u > "$RES/warnings-$name.txt" || true
  echo "warnings: $(wc -l < "$RES/warnings-$name.txt")"
  for f in "$B"/tureen*.exe; do
    if [ "$strip" = yes ]; then x86_64-w64-mingw32-strip -o "$f.stripped" "$f"; else cp "$f" "$f.stripped"; fi
    printf '%s %s %s\n' "$(basename "$f")" "$(stat -c %s "$f")" "$(stat -c %s "$f.stripped")"
  done | tee "$RES/sizes-$name.txt"
  pe_flags "$B" | tee "$RES/pe-flags-$name.txt"
  python3 "$HERE/check_hardening.py" compile "$B" | tee "$RES/hardening-compile-$name.txt"
  python3 "$HERE/verify_binary.py" --graph "$B"
  python3 "$HERE/verify_binary.py" "$B/tureen-runtime.exe" "$B/tureen-runtime.exe.stripped"
  {
    if wine "$B/test_plugin_abi.exe" "$(winepath -w "$B/example_plugin.dll")"; then
      echo "test_plugin_abi: passed"
    else
      echo "test_plugin_abi: FAILED"
    fi
    for t in json util runtime ops policy pack modules; do
      if wine "$B/test_$t.exe" > "$WORK/test-$name-$t.log" 2>&1; then
        echo "test_$t: passed ($(tail -1 "$WORK/test-$name-$t.log" | tr -d '\r'))"
      else
        echo "test_$t: FAILED"; tail -30 "$WORK/test-$name-$t.log"
      fi
    done
    fx="$(winepath -w "$SRC/tests/cli/tureen.json" 2>/dev/null)"
    if wine "$B/tureen.exe" permissions explain window.setTitle --config "$fx" --args '{"title":"x"}' \
        > "$WORK/cli-$name.log" 2>&1 && grep -q ALLOWED "$WORK/cli-$name.log"; then
      echo "tureen permissions explain: passed"
    else
      echo "tureen permissions explain: FAILED"; tail -20 "$WORK/cli-$name.log"
    fi
    # Phase 4: create and info.
    rm -rf "$WORK/cli-app-$name"
    if wine "$B/tureen.exe" create "$(winepath -w "$WORK/cli-app-$name")" --json > "$WORK/cli-create-$name.log" 2>&1 \
        && [ -f "$WORK/cli-app-$name/web/index.html" ] \
        && wine "$B/tureen.exe" info --project "$(winepath -w "$WORK/cli-app-$name")" --json \
          > "$WORK/cli-info-$name.log" 2>&1 && grep -q '"root":"web"' "$WORK/cli-info-$name.log"; then
      echo "tureen create, info: passed"
    else
      echo "tureen create, info: FAILED"; tail -n 20 "$WORK/cli-create-$name.log" "$WORK/cli-info-$name.log" 2>&1 | sed "s|$WORK/|<work>/|g"
    fi
    # The session host creates its named pipe and starts the dev runtime;
    # Wine has no WebView2, so the runtime never connects and the session
    # ends with an error result (exit 1). The real session runs in the
    # GitHub Actions windows job.
    code=0
    timeout 180 wine "$B/tureen.exe" dev --project "$(winepath -w "$WORK/cli-app-$name")" --json \
      > "$WORK/cli-dev-$name.log" 2>&1 || code=$?
    if [ "$code" = 1 ] && grep -q '"type":"session"' "$WORK/cli-dev-$name.log" \
        && grep '"type":"result"' "$WORK/cli-dev-$name.log" | grep -q '"ok":false'; then
      echo "tureen dev: session pipe created, runtime started, clean error exit under Wine (passed)"
    else
      echo "tureen dev: FAILED (exit $code)"; tail -20 "$WORK/cli-dev-$name.log"
    fi
    # Phase 5: the generic runtime starts and reports its version. These
    # builds have no Windows OpenSSL, so the store and packaging report
    # E_UNSUPPORTED (exit 4); the windows job builds them with vcpkg.
    if wine "$B/tureen-runtime.exe" --version > "$WORK/rt-version-$name.log" 2>&1 \
        && grep -q '"runtime":"' "$WORK/rt-version-$name.log"; then
      echo "tureen-runtime --version: passed ($(tr -d '\r' < "$WORK/rt-version-$name.log" | head -1))"
    else
      echo "tureen-runtime --version: FAILED"; tail -20 "$WORK/rt-version-$name.log"
    fi
    code=0
    wine "$B/tureen.exe" build --project "$(winepath -w "$WORK/cli-app-$name")" --json > "$WORK/cli-build-$name.log" 2>&1 \
      || code=$?
    if [ "$code" = 4 ] && grep -q E_UNSUPPORTED "$WORK/cli-build-$name.log"; then
      echo "tureen build: E_UNSUPPORTED as documented (passed)"
    else
      echo "tureen build: FAILED (exit $code)"; tail -20 "$WORK/cli-build-$name.log"
    fi
  } | tee "$RES/tests-wine-$name.txt"
  if grep -q FAILED "$RES/tests-wine-$name.txt"; then exit 1; fi
}

if has msvc; then
  log "MSVC toolchain: Clang $CLANG_VERSION from apt.llvm.org, headers and libraries via msvc-wine"
  curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | sudo tee /etc/apt/trusted.gpg.d/apt.llvm.org.asc >/dev/null
  sudo chmod 644 /etc/apt/trusted.gpg.d/apt.llvm.org.asc
  CODENAME="$(. /etc/os-release; echo "$VERSION_CODENAME")"
  echo "deb http://apt.llvm.org/$CODENAME/ llvm-toolchain-$CODENAME-$CLANG_VERSION main" \
    | sudo tee /etc/apt/sources.list.d/llvm.list >/dev/null
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    "clang-$CLANG_VERSION" "lld-$CLANG_VERSION" "llvm-$CLANG_VERSION" >/dev/null
  LLVM_BIN="/usr/lib/llvm-$CLANG_VERSION/bin"
  mkdir -p "$WORK/bin"
  ln -sf "$LLVM_BIN/clang" "$WORK/bin/clang-cl"
  ln -sf "$LLVM_BIN/lld" "$WORK/bin/lld-link"
  ln -sf "$LLVM_BIN/llvm-ar" "$WORK/bin/llvm-lib"
  ln -sf "$LLVM_BIN/llvm-rc" "$WORK/bin/llvm-rc"
  MS="$WORK/msvc"
  if [ ! -d "$MS/kits" ] && [ ! -d "$MS/Windows Kits" ]; then
    rm -rf "$WORK/msvc-wine" "$MS"
    git init -q "$WORK/msvc-wine"
    git -C "$WORK/msvc-wine" fetch -q --depth 1 https://github.com/mstorsjo/msvc-wine 5dd115047b7ddcbb53cbc8b5b14163a20f4334fe
    git -C "$WORK/msvc-wine" checkout -q --detach FETCH_HEAD
    "$WORK/msvc-wine/vsdownload.py" --accept-license --dest "$MS" --architecture x64 \
      > "$WORK/vsdownload.log" 2>&1 || { tail -30 "$WORK/vsdownload.log"; exit 1; }
    # Also normalizes header and library name case for case-sensitive file systems.
    "$WORK/msvc-wine/install.sh" "$MS" > "$WORK/install.log" 2>&1 || { tail -30 "$WORK/install.log"; exit 1; }
  fi
  shopt -s nullglob
  vcdirs=("$MS"/vc/tools/msvc/* "$MS"/VC/Tools/MSVC/*)
  shopt -u nullglob
  (( ${#vcdirs[@]} )) || { echo "MSVC toolset missing" >&2; exit 1; }
  VCDIR="$(printf '%s\n' "${vcdirs[@]}" | sort -V | tail -1)"
  eval "$(python3 - "$MS" "$VCDIR" <<'PY'
import glob, os, sys
ms, vc = sys.argv[1:3]
def pick(pats):
    for p in pats:
        g = sorted(glob.glob(os.path.join(ms, p)))
        if g: return g[-1]
    return ""
inc = os.path.dirname(pick(["kits/10/include/*/ucrt", "Windows Kits/10/Include/*/ucrt", "kits/10/Include/*/ucrt"]))
lib = os.path.dirname(pick(["kits/10/lib/*/ucrt", "Windows Kits/10/Lib/*/ucrt", "kits/10/Lib/*/ucrt"]))
incs = [os.path.join(vc, "include")] + [os.path.join(inc, d) for d in ("ucrt", "um", "shared", "winrt")]
libs = [os.path.join(vc, "lib", "x64"), os.path.join(lib, "ucrt", "x64"), os.path.join(lib, "um", "x64")]
print(f"export INCLUDE='{';'.join(incs)}'")
print(f"export LIB='{';'.join(libs)}'")
print(f"SDK_VERSION='{os.path.basename(inc)}'")
PY
)"
  {
    echo "clang-cl: $("$WORK/bin/clang-cl" --version | head -1)"
    echo "MSVC tools: $(basename "$VCDIR")"
    echo "Windows SDK: $SDK_VERSION"
  } >> "$RES/probe.txt"
  log "build (clang-cl, MSVC ABI, static WebView2 loader, Release)"
  PATH="$WORK/bin:$PATH" build_and_test msvc no \
    -DCMAKE_TOOLCHAIN_FILE="$SRC/cmake/clang-cl.cmake" -DTUREEN_WV2_STATIC=ON
fi

if has mingw; then
  echo "mingw: $(x86_64-w64-mingw32-g++-posix --version | head -1)" >> "$RES/probe.txt"
  log "build (mingw-w64 GCC, Release)"
  build_and_test mingw yes -DCMAKE_TOOLCHAIN_FILE="$SRC/cmake/mingw-w64.cmake"
fi
cat "$RES/probe.txt"
log "done"
