#!/usr/bin/env bash
# C++ hardening on Windows with the MSVC ABI, from a disposable Linux builder.
#   1. toolchain: Microsoft's cl.exe and link.exe run under Wine (msvc-wine),
#      and clang-cl + lld-link against the same MSVC headers and libraries
#   2. flags:     which hardening flags each compiler accepts (warnings as errors)
#   3. traps:     traps.cpp per build variant, run under Wine; also the
#                 mingw-w64 build from run.sh
#   4. e1:        E1 Windows C++ prototype, plain vs hardened: size, build
#                 time and PE hardening bits (WebView2 is not available under
#                 Wine, so the app is not run)
# Wine is not Windows: the traps show what the binaries do, not how Windows
# reports it. Usage: ./msvc.sh   (WORK and RES can be set in the environment)
set -euo pipefail
trap 'echo "failed at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
P1="$(dirname "$HERE")"; E1="$P1/e1"
WORK="${WORK:-/var/tmp/tureen-msvc}"
RES="${RES:-$HERE/results/msvc}"
MS="$WORK/msvc"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
dt() { python3 -c "print(round($2-$1,2))"; }
export WINEPREFIX="$WORK/wine" WINEDEBUG="-all" WINEDLLOVERRIDES="mscoree,mshtml="

log "probe"
{
  echo "date: $(date -u +%FT%TZ)"
  echo "kernel: $(uname -s) $(uname -r | cut -d. -f1,2)"; echo "arch: $(uname -m)"
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cpus: $(nproc)"; free -m | awk '/Mem:/{print "memory: " $2 " MiB"}'
  df -h / | awk 'NR==2{print "disk free: " $4}'
} | tee "$RES/probe.txt"

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  wine wine64 msitools clang lld llvm git python3 ca-certificates curl xz-utils \
  gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64 >/dev/null
# The current MSVC STL requires a recent Clang (STL1000); Debian's is older,
# so take Clang from apt.llvm.org.
CLANG_VERSION="${CLANG_VERSION:-22}"
curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | sudo tee /etc/apt/trusted.gpg.d/apt.llvm.org.asc >/dev/null
sudo chmod 644 /etc/apt/trusted.gpg.d/apt.llvm.org.asc
echo "deb http://apt.llvm.org/$(. /etc/os-release; echo "$VERSION_CODENAME")/ llvm-toolchain-$(. /etc/os-release; echo "$VERSION_CODENAME")-$CLANG_VERSION main" \
  | sudo tee /etc/apt/sources.list.d/llvm.list >/dev/null
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  "clang-$CLANG_VERSION" "lld-$CLANG_VERSION" >/dev/null
# clang and lld pick their MSVC mode from the name they are called with.
LLVM_BIN="/usr/lib/llvm-$CLANG_VERSION/bin"
mkdir -p "$WORK/bin"; export PATH="$WORK/bin:$PATH"
ln -sf "$LLVM_BIN/clang" "$WORK/bin/clang-cl"
ln -sf "$LLVM_BIN/lld" "$WORK/bin/lld-link"
CLANG_CL="$WORK/bin/clang-cl"
wineboot -i >/dev/null 2>&1 || true
# No interactive debugger on an unhandled exception: the process just ends.
wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\AeDebug' /v Debugger /d '' /f >/dev/null 2>&1 || true

log "1. MSVC toolchain (msvc-wine)"
if [ ! -x "$MS/bin/x64/cl" ]; then
  rm -rf "$WORK/msvc-wine"
  git clone -q --depth 1 https://github.com/mstorsjo/msvc-wine "$WORK/msvc-wine"
  ARCH=(); "$WORK/msvc-wine/vsdownload.py" --help 2>&1 | grep -q -- '--architecture' && ARCH=(--architecture x64)
  "$WORK/msvc-wine/vsdownload.py" --accept-license --dest "$MS" "${ARCH[@]}" > "$WORK/vsdownload.log" 2>&1 \
    || { tail -30 "$WORK/vsdownload.log"; exit 1; }
  "$WORK/msvc-wine/install.sh" "$MS" > "$WORK/install.log" 2>&1 || { tail -30 "$WORK/install.log"; exit 1; }
fi
CL="$MS/bin/x64/cl"; LINK="$MS/bin/x64/link"
VCDIR="$(ls -d "$MS"/vc/tools/msvc/* "$MS"/VC/Tools/MSVC/* 2>/dev/null | sort -V | tail -1)"
# Paths for the native clang-cl and lld-link (no Wine), from the same install.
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
print(f"NATIVE_INCLUDE='{';'.join(incs)}'")
print(f"NATIVE_LIB='{';'.join(libs)}'")
print(f"SDK_VERSION='{os.path.basename(inc)}'")
PY
)"
ccl() { INCLUDE="$NATIVE_INCLUDE" LIB="$NATIVE_LIB" "$CLANG_CL" "$@"; }
STL_H="$(grep -rlE '_MSVC_STL_HARDENING' "$VCDIR/include" 2>/dev/null | xargs -r -n1 basename | sort -u | tr '\n' ' ')"
[ -n "$STL_H" ] || STL_H="not found"
{
  echo "msvc-wine: $(git -C "$WORK/msvc-wine" rev-parse --short HEAD 2>/dev/null || echo cached)"
  echo "MSVC tools: $(basename "$VCDIR")"
  echo "Windows SDK: $SDK_VERSION"
  echo "cl: $("$CL" 2>&1 | tr -d '\r' | grep -m1 'Version' || true)"
  echo "clang-cl: $("$CLANG_CL" --version | head -1)"
  echo "wine: $(wine --version)"
  echo "mingw g++: $(x86_64-w64-mingw32-g++ --version | head -1)"
  echo "headers that mention _MSVC_STL_HARDENING: $STL_H"
} | tee "$RES/compilers.txt"

# Flag sets. Sources: Microsoft compiler and linker option docs (/GS, /sdl,
# /guard:cf, /CETCOMPAT, /DYNAMICBASE, /NXCOMPAT, /HIGHENTROPYVA) and the
# MSVC STL hardening macro. MSVC has no _FORTIFY_SOURCE and no
# undefined-behavior traps in release builds; clang-cl adds them.
CL_PLAIN=(/nologo /std:c++17 /O2 /MT /EHsc)
CL_HARD=(/nologo /std:c++17 /O2 /MT /EHsc /GS /sdl /guard:cf /D_MSVC_STL_HARDENING=1)
CCL_HARD=(/nologo /std:c++17 /O2 /MT /EHsc /GS /guard:cf /D_MSVC_STL_HARDENING=1 -ftrivial-auto-var-init=zero
          -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all)
CCL_HARD_U=("${CCL_HARD[@]}" -fsanitize=unsigned-integer-overflow)
LINK_HARD=(/DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /GUARD:CF /CETCOMPAT)
WIN_H=(-D_FORTIFY_SOURCE=2 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong -ftrivial-auto-var-init=zero
       -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-undefined-trap-on-error
       -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)

log "2. flags"
F="$WORK/flags"; mkdir -p "$F"; printf '#include <vector>\nint main(){std::vector<int> v(1); return v[0];}\n' > "$F/t.cpp"
: > "$RES/flags.txt"
for f in /GS /sdl /guard:cf /guard:ehcont /D_MSVC_STL_HARDENING=1; do
  out="$(cd "$F" && "$CL" /nologo /std:c++17 /EHsc /WX /c t.cpp "$f" 2>&1 | tr -d '\r' || true)"
  if echo "$out" | grep -qiE 'D9002|warning|error'; then r="rejected: $(echo "$out" | grep -iE 'D9002|warning|error' | head -1)"; else r=ok; fi
  echo "cl $f $r" | tee -a "$RES/flags.txt"
done
for f in "${LINK_HARD[@]}"; do
  out="$(cd "$F" && "$CL" /nologo /std:c++17 /EHsc /c t.cpp >/dev/null 2>&1; "$LINK" /nologo /WX t.obj "$f" 2>&1 | tr -d '\r' || true)"
  if echo "$out" | grep -qiE 'warning|error'; then r="rejected: $(echo "$out" | grep -iE 'warning|error' | head -1)"; else r=ok; fi
  echo "link $f $r" | tee -a "$RES/flags.txt"
done
for f in /GS /guard:cf /D_MSVC_STL_HARDENING=1 -ftrivial-auto-var-init=zero \
         -fsanitize=signed-integer-overflow,bounds,shift -fsanitize=unsigned-integer-overflow; do
  if out="$(cd "$F" && ccl /nologo /std:c++17 /EHsc /WX -fsanitize-trap=all -c t.cpp "$f" 2>&1)" && ! echo "$out" | grep -qi warning; then r=ok
  else r="rejected: $(echo "$out" | head -1)"; fi
  echo "clang-cl $f $r" | tee -a "$RES/flags.txt"
done

log "3. traps (run under Wine)"
T="$WORK/traps"; mkdir -p "$T"; cp "$HERE/traps.cpp" "$T/"
build_cl() { (cd "$T" && "$CL" "${@:2}" traps.cpp /Fe"$1.exe" /link "${LINK_ARGS[@]}" > "$1.log" 2>&1) || tail -20 "$T/$1.log"; }
LINK_ARGS=(); build_cl cl-plain "${CL_PLAIN[@]}"
LINK_ARGS=("${LINK_HARD[@]}"); build_cl cl-hard "${CL_HARD[@]}"
(cd "$T" && ccl "${CCL_HARD[@]}" -fuse-ld=lld traps.cpp /Feclang-cl-hard.exe /link "${LINK_HARD[@]}" > clang-cl-hard.log 2>&1) || tail -20 "$T/clang-cl-hard.log"
(cd "$T" && ccl "${CCL_HARD_U[@]}" -fuse-ld=lld traps.cpp /Feclang-cl-hard-u.exe /link "${LINK_HARD[@]}" > clang-cl-hard-u.log 2>&1) || tail -20 "$T/clang-cl-hard-u.log"
x86_64-w64-mingw32-g++ -std=c++17 -O2 "${WIN_H[@]}" -o "$T/mingw-hard.exe" "$T/traps.cpp" -static-libstdc++ -static-libgcc -static \
  > "$T/mingw.log" 2>&1 || x86_64-w64-mingw32-g++ -std=c++17 -O2 "${WIN_H[@]}" -o "$T/mingw-hard.exe" "$T/traps.cpp" \
  -static-libstdc++ -static-libgcc -static -lssp >> "$T/mingw.log" 2>&1 || tail -20 "$T/mingw.log"
python3 - "$T" "$RES/traps.json" <<'PY'
import json, os, subprocess, sys
t, out = sys.argv[1:3]
cases = [("vector", 4), ("string_view", 4), ("array", 4), ("signed_add", 5),
         ("unsigned_add", 5), ("shift", 40), ("memcpy", 32)]
res = {}
for v in ("cl-plain", "cl-hard", "clang-cl-hard", "clang-cl-hard-u", "mingw-hard"):
    exe = os.path.join(t, v + ".exe")
    if not os.path.exists(exe):
        res[v] = {"error": "not built"}; continue
    ok = subprocess.run(["wine", exe, "vector", "0"], capture_output=True, text=True, timeout=120)
    row = {"sanity (vector 0)": ok.stdout.strip()}
    for c, n in cases:
        try:
            p = subprocess.run(["wine", exe, c, str(n)], capture_output=True, text=True, timeout=120)
            o = p.stdout.strip()
            if "continued" in o:
                outcome = "continues" if p.returncode == 0 else f"continues, then ends with exit {p.returncode}"
            else:
                outcome = f"stops (exit {p.returncode})"
            row[c] = {"outcome": outcome, "exit": p.returncode, "stdout": o[:200],
                      "stderr": " | ".join(l for l in p.stderr.splitlines() if l.strip())[:300]}
        except subprocess.TimeoutExpired:
            row[c] = {"outcome": "timeout"}
    res[v] = row
json.dump(res, open(out, "w"), indent=1)
for v, row in res.items():
    print(v, {k: (x["outcome"] if isinstance(x, dict) else x) for k, x in row.items()})
PY

log "4. E1 prototype, MSVC ABI (WebView2 SDK from NuGet)"
SDK="$WORK/wv2"; mkdir -p "$SDK"
python3 - "$SDK" <<'PY'
import io, json, re, sys, urllib.request, zipfile
sdk = sys.argv[1]
base = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2"
ver = [v for v in json.load(urllib.request.urlopen(f"{base}/index.json"))["versions"] if re.fullmatch(r"[0-9.]+", v)][-1]
z = zipfile.ZipFile(io.BytesIO(urllib.request.urlopen(f"{base}/{ver}/microsoft.web.webview2.{ver}.nupkg").read()))
open(f"{sdk}/WebView2.h", "wb").write(z.read("build/native/include/WebView2.h"))
open(f"{sdk}/WebView2LoaderStatic.lib", "wb").write(z.read("build/native/x64/WebView2LoaderStatic.lib"))
open(f"{sdk}/version", "w").write(ver)
print("webview2 sdk", ver)
PY
WB="$WORK/e1"; rm -rf "$WB"; mkdir -p "$WB"
cp "$E1/win/pal_win.c" "$E1/win/tureen_pal.h" "$E1/win/main.cpp" "$SDK/WebView2.h" "$WB/"
python3 - "$E1/web/index.html" "$WB/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
open(sys.argv[2], "w").write(f"static const unsigned char index_html[] = {{{','.join(map(str, data))}}};\nstatic const unsigned int index_html_len = {len(data)};\n")
PY
E1_BASE=(/nologo /std:c++17 /O1 /MT /GR- /D_HAS_EXCEPTIONS=0 /D_CRT_SECURE_NO_WARNINGS)
WINLIBS=(ole32.lib shlwapi.lib user32.lib)
e1_cl() {  # name, extra compile flags..., then link flags in LINK_ARGS
  local n="$1"; shift
  (cd "$WB" && "$CL" "${E1_BASE[@]}" "$@" main.cpp pal_win.c /Fe"$n.exe" /link "${WINLIBS[@]}" "${LINK_ARGS[@]}" > "$n.log" 2>&1) \
    || { tail -20 "$WB/$n.log"; return 1; }
}
t0=$(secs); LINK_ARGS=(); e1_cl e1-cl || true; t1=$(secs); tp=$(dt "$t0" "$t1")
t0=$(secs); LINK_ARGS=("${LINK_HARD[@]}"); e1_cl e1-cl-hard /GS /sdl /guard:cf /D_MSVC_STL_HARDENING=1 || true; t1=$(secs); th=$(dt "$t0" "$t1")
t0=$(secs)
(cd "$WB" && ccl "${E1_BASE[@]}" /GS /guard:cf /D_MSVC_STL_HARDENING=1 -ftrivial-auto-var-init=zero \
  -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all -fuse-ld=lld main.cpp pal_win.c \
  /Fee1-clang-cl-hard.exe /link "${WINLIBS[@]}" "${LINK_HARD[@]}" > e1-clang-cl-hard.log 2>&1) || tail -20 "$WB/e1-clang-cl-hard.log"
t1=$(secs); tc=$(dt "$t0" "$t1")
# Same hardened clang-cl build with Microsoft's static loader instead of
# WebView2Loader.dll; record whether the DLL is still imported.
cp "$SDK/WebView2LoaderStatic.lib" "$WB/"
(cd "$WB" && ccl "${E1_BASE[@]}" /DTUREEN_WV2_STATIC /GS /guard:cf /D_MSVC_STL_HARDENING=1 -ftrivial-auto-var-init=zero \
  -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all -fuse-ld=lld main.cpp pal_win.c \
  /Fee1-clang-cl-hard-static-loader.exe /link "${WINLIBS[@]}" WebView2LoaderStatic.lib advapi32.lib shell32.lib \
  oleaut32.lib version.lib "${LINK_HARD[@]}" > e1-static-loader.log 2>&1) || tail -20 "$WB/e1-static-loader.log"
{
  echo "WebView2 SDK: $(cat "$SDK/version")"
  for f in e1-clang-cl-hard e1-clang-cl-hard-static-loader; do
    p="$WB/$f.exe"
    if [ -f "$p" ]; then
      echo "## $f.exe: $(stat -c %s "$p") bytes, $(xz -9e -c "$p" | wc -c) xz"
      llvm-readobj --coff-imports "$p" | grep -E '^ *Name: .*\.(dll|DLL)' | sed -E 's/^ *Name: //' | sort -u | tr '\n' ' '; echo
    else
      echo "## $f.exe: not built"; grep -v '^ *$' "$WB/e1-static-loader.log" | head -20 | sed -E "s#$WORK/##g"
    fi
  done
} | tee "$RES/e1-webview2-loader.txt"
python3 - "$RES/e1-build.json" "$WB" "$tp" "$th" "$tc" <<'PY'
import json, lzma, os, sys
out, wb, tp, th, tc = sys.argv[1:6]
def sz(n, t):
    p = os.path.join(wb, n + ".exe")
    if not os.path.exists(p): return {"error": "not built"}
    d = open(p, "rb").read()
    return {"bytes": len(d), "xz_bytes": len(lzma.compress(d, preset=9 | lzma.PRESET_EXTREME)), "build_s": float(t)}
r = {"note": "build_s for cl.exe includes Wine start-up; not comparable with native compilers",
     "cl_plain": sz("e1-cl", tp), "cl_hardened": sz("e1-cl-hard", th), "clang_cl_hardened": sz("e1-clang-cl-hard", tc)}
json.dump(r, open(out, "w"), indent=1); print(json.dumps(r, indent=1))
PY

log "5. PE hardening bits"
shopt -s nullglob
{
  for f in "$T"/*.exe "$WB"/*.exe; do
    echo "## $(basename "$f")"
    llvm-readobj --file-headers "$f" | grep -E 'IMAGE_DLL_CHARACTERISTICS_(DYNAMIC_BASE|HIGH_ENTROPY_VA|NX_COMPAT|GUARD_CF)' | tr -s ' ' | sed 's/^ //' | sort -u | tr '\n' ' '; echo
    printf 'CF guard table entries: %s\n' "$(llvm-readobj --coff-load-config "$f" 2>/dev/null | grep -m1 -E 'GuardCFFunctionCount' | tr -s ' ' || echo none)"
    printf 'CET compatible: %s\n' "$(llvm-readobj --coff-debug-directory "$f" 2>/dev/null | grep -c 'IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT' || true)"
    printf 'ud2: %s, int 0x29 (__fastfail): %s\n' \
      "$(llvm-objdump -d "$f" | grep -cE $'\tud2' || true)" \
      "$(llvm-objdump -d "$f" | grep -cE 'int[[:space:]]+\$0x29' || true)"
  done
} | tee "$RES/pe-check.txt"
