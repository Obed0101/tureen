#!/usr/bin/env bash
# C++ hardening follow-up to E1 and E2: can a C++ runtime stop on the same
# bugs a Zig ReleaseSafe build stops on, and what does it cost?
#   1. flags:  which hardening flags each compiler accepts
#   2. traps:  traps.cpp / traps.zig, one bug per case, per build variant
#   3. e1:     E1 C++ prototype, plain vs hardened: size, build time
#              (Linux and Windows cross build), startup, memory and IPC (Linux)
#   4. e2:     E2 C++ bridge, plain vs hardened: differential check against
#              Rust on a fresh fuzz corpus, and throughput (bench.c)
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
# Usage: ./run.sh   (FUZZ_SECONDS, RUNS and RES can be set in the environment)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
P1="$(dirname "$HERE")"; E1="$P1/e1"; E2="$P1/e2"
WORK="${WORK:-/var/tmp/tureen-hardening}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
FUZZ_SECONDS="${FUZZ_SECONDS:-300}"
RUNS="${RUNS:-20}"
UFUZZ_SECONDS="${UFUZZ_SECONDS:-180}"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
dt() { python3 -c "print(round($2-$1,2))"; }

# Hardening flag sets. Sources: OpenSSF "Compiler Options Hardening Guide for
# C and C++", GCC -fhardened, libstdc++ _GLIBCXX_ASSERTIONS, libc++ hardening
# modes. Undefined-behavior checks use trap mode: no sanitizer runtime.
GCC_H=(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong
       -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero
       -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-undefined-trap-on-error -fPIE)
CLANG_H=(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong
         -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero
         -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-trap=all -fPIE)
LIBCXX_H=(-stdlib=libc++ -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
          -fstack-protector-strong -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero
          -fsanitize=signed-integer-overflow,unsigned-integer-overflow,bounds,shift -fsanitize-trap=all -fPIE)
LD_H=(-pie -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
# Windows (mingw-w64 g++): no stack clash or CET flags; PE linker flags instead.
WIN_H=(-D_FORTIFY_SOURCE=2 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong -ftrivial-auto-var-init=zero
       -fsanitize=signed-integer-overflow,bounds,shift -fsanitize-undefined-trap-on-error)
WIN_LD_H=(-Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)

log "probe"
{
  echo "date: $(date -u +%FT%TZ)"
  echo "kernel: $(uname -s) $(uname -r | cut -d. -f1,2)"; echo "arch: $(uname -m)"
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cpus: $(nproc)"; free -m | awk '/Mem:/{print "memory: " $2 " MiB"}'
} | tee "$RES/probe.txt"

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  build-essential g++ clang libc++-dev libc++abi-dev libwebkit2gtk-4.1-dev pkg-config xvfb xauth \
  gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64 curl ca-certificates xz-utils python3 binutils >/dev/null
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends libclang-rt-dev >/dev/null 2>&1 \
  || sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends "libclang-rt-$(clang -dumpversion | cut -d. -f1)-dev" >/dev/null
{
  echo "g++: $(g++ --version | head -1)"
  echo "clang++: $(clang++ --version | head -1)"
  echo "mingw g++: $(x86_64-w64-mingw32-g++ --version | head -1)"
  echo "glibc: $(ldd --version | head -1)"
} | tee "$RES/compilers.txt"

log "toolchains (Zig, Rust)"
export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
  RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null 2>&1
fi
python3 - "$ZIG_VERSION" "$WORK" <<'PY'
import hashlib, json, os, platform, sys, tarfile, urllib.request
ver, work = sys.argv[1:3]
if not os.path.exists(os.path.join(work, "zig.path")):
    e = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))[ver][f"{platform.machine()}-linux"]
    d = urllib.request.urlopen(e["tarball"]).read()
    if hashlib.sha256(d).hexdigest() != e["shasum"]: sys.exit("zig checksum mismatch")
    open(os.path.join(work, "zig.tar.xz"), "wb").write(d)
    tarfile.open(os.path.join(work, "zig.tar.xz")).extractall(os.path.join(work, "zig"), filter="data")
    z = next(os.path.join(r, "zig") for r, _, fs in os.walk(os.path.join(work, "zig")) if "zig" in fs)
    open(os.path.join(work, "zig.path"), "w").write(z)
PY
ZIG="$(cat "$WORK/zig.path")"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
unset RUSTC_WRAPPER CARGO_BUILD_TARGET CARGO_TARGET_DIR
echo "zig $("$ZIG" version), $("$CARGO_HOME/bin/rustc" -V)"

B="$WORK/build"; rm -rf "$B"; mkdir -p "$B"

log "1. flags accepted by each compiler (-Werror on an empty program)"
printf 'int main() { return 0; }\n' > "$B/empty.cpp"
probe_flags() {  # name compiler extra-args -- flags...
  local name="$1" cxx="$2"; shift 2
  local extra=(); while [ "$1" != "--" ]; do extra+=("$1"); shift; done; shift
  for f in "$@"; do
    if "$cxx" "${extra[@]}" -Werror "$f" -O2 -o "$B/empty-$name" "$B/empty.cpp" > "$B/flag.err" 2>&1; then r=ok
    else r="rejected: $(grep -m1 -iE 'error|warning' "$B/flag.err" | cut -c1-160)"; fi
    printf '%-8s %-60s %s\n' "$name" "$f" "$r"
  done
}
{
  # Sanitizer flags are probed together with the trap flag (no runtime library).
  probe_flags gcc g++ -fsanitize-undefined-trap-on-error -- "${GCC_H[@]}" "${LD_H[@]}"
  probe_flags clang clang++ -fsanitize-trap=all -- "${CLANG_H[@]}" "${LD_H[@]}"
  probe_flags libcxx clang++ -stdlib=libc++ -fsanitize-trap=all -- "${LIBCXX_H[@]:1}"
  probe_flags mingw x86_64-w64-mingw32-g++ -fsanitize-undefined-trap-on-error -- "${WIN_H[@]}" "${WIN_LD_H[@]}"
} | tee "$RES/flags.txt"
# Drop any mingw flag the compiler rejected, and record it.
WIN_OK=(); for f in "${WIN_H[@]}" "${WIN_LD_H[@]}"; do
  awk -v f="$f" '$1 == "mingw" && $2 == f && $3 == "ok" {found = 1} END {exit !found}' "$RES/flags.txt" && WIN_OK+=("$f"); done
echo "mingw flags used: ${WIN_OK[*]}" | tee -a "$RES/flags.txt"

log "2. traps"
T="$B/traps"; mkdir -p "$T"
g++ -std=c++17 -O2 -o "$T/gcc-plain" "$HERE/traps.cpp"
g++ -std=c++17 -O2 "${GCC_H[@]}" "${LD_H[@]}" -o "$T/gcc-hard" "$HERE/traps.cpp"
clang++ -std=c++17 -O2 "${CLANG_H[@]}" "${LD_H[@]}" -o "$T/clang-hard" "$HERE/traps.cpp"
clang++ -std=c++17 -O2 "${CLANG_H[@]}" -fsanitize=unsigned-integer-overflow "${LD_H[@]}" -o "$T/clang-hard-u" "$HERE/traps.cpp"
clang++ -std=c++17 -O2 "${LIBCXX_H[@]}" "${LD_H[@]}" -o "$T/libcxx-hard" "$HERE/traps.cpp"
mkdir -p "$T/zig"; cp "$HERE/traps.zig" "$E1/zig/src/tuned.zig" "$T/zig/"
(cd "$T/zig" && "$ZIG" build-exe traps.zig -O ReleaseSafe -fstrip -lc -femit-bin="$T/zig-tuned")
WIN_LIBS=(-static-libstdc++ -static-libgcc)
x86_64-w64-mingw32-g++ -std=c++17 -O2 "${WIN_OK[@]}" -o "$T/mingw-hard.exe" "$HERE/traps.cpp" "${WIN_LIBS[@]}" > "$T/mingw.err" 2>&1 \
  || x86_64-w64-mingw32-g++ -std=c++17 -O2 "${WIN_OK[@]}" -o "$T/mingw-hard.exe" "$HERE/traps.cpp" "${WIN_LIBS[@]}" -lssp >> "$T/mingw.err" 2>&1 \
  && echo "mingw traps.exe: built (not run: no Windows host)" | tee "$RES/traps-windows.txt" \
  || { echo "mingw traps.exe: build failed"; head -20 "$T/mingw.err"; } | tee "$RES/traps-windows.txt"
python3 - "$T" "$RES/traps.json" <<'PY'
import json, os, signal, subprocess, sys
T, out = sys.argv[1:3]
cases = [("vector", 4), ("string_view", 4), ("array", 4), ("signed_add", 5), ("unsigned_add", 5), ("shift", 40), ("memcpy", 32)]
variants = ["gcc-plain", "gcc-hard", "clang-hard", "clang-hard-u", "libcxx-hard", "zig-tuned"]
res = {}
for v in variants:
    res[v] = {}
    for c, n in cases:
        p = subprocess.run([os.path.join(T, v), c, str(n)], capture_output=True, text=True, errors="replace", timeout=10)
        rc = p.returncode
        how = f"signal {signal.Signals(-rc).name}" if rc < 0 else f"exit {rc}"
        stopped = "continued" not in p.stdout
        res[v][c] = {"stopped": stopped, "how": how, "stdout": p.stdout.strip()[:80], "stderr": p.stderr.strip().splitlines()[0][:120] if p.stderr.strip() else ""}
json.dump(res, open(out, "w"), indent=2)
w = max(len(c) for c, _ in cases)
print(" " * (w + 2) + "".join(f"{v:>14}" for v in variants))
for c, _ in cases:
    print(f"{c:<{w + 2}}" + "".join(f"{('STOP ' + res[v][c]['how'].split()[-1]) if res[v][c]['stopped'] else 'continued':>14}" for v in variants))
PY

elfcheck() {  # binary -> one JSON object with hardening properties
  python3 - "$1" <<'PY'
import json, re, subprocess, sys
p = sys.argv[1]
r = lambda *a: subprocess.run(a, capture_output=True, text=True).stdout
h, d, l, s = r("readelf", "-hW", p), r("readelf", "-dW", p), r("readelf", "-lW", p), r("readelf", "--dyn-syms", "-W", p)
dis = r("objdump", "-d", "--no-show-raw-insn", p)
print(json.dumps({
    "pie": "DYN" in h, "bind_now": bool(re.search(r"BIND_NOW|\(FLAGS(_1)?\).*\bNOW\b", d)),
    "relro": "GNU_RELRO" in l, "nx_stack": bool(re.search(r"GNU_STACK.* RW ", l)),
    "fortify_calls": sorted(set(re.findall(r"(__\w+_chk)\b", s))), "stack_chk": "__stack_chk_fail" in s,
    "ud2_traps": len(re.findall(r"\tud2", dis)), "endbr64": len(re.findall(r"\tendbr64", dis)),
    "glibcxx_assert_fail": "__glibcxx_assert_fail" in s}))
PY
}

log "3. E1 C++ prototype: plain vs hardened"
EB="$B/e1"; mkdir -p "$EB"; cp "$E1/cpp/main.cpp" "$EB/"
python3 - "$E1/web/index.html" "$EB/index_html.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
open(sys.argv[2], "w").write(f"static const unsigned char index_html[] = {{{','.join(map(str, data))}}};\nstatic const unsigned int index_html_len = {len(data)};\n")
PY
libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"
BASE=(-std=c++17 -Os -s -fno-exceptions -fno-rtti)
t0=$(secs); c++ "${BASE[@]}" -o "$EB/e1-cpp" "$EB/main.cpp" $(pkg-config --cflags --libs $libs); t1=$(secs); tl=$(dt "$t0" "$t1")
t0=$(secs); c++ "${BASE[@]}" "${GCC_H[@]}" "${LD_H[@]}" -o "$EB/e1-cpp-hard" "$EB/main.cpp" $(pkg-config --cflags --libs $libs); t1=$(secs); tlh=$(dt "$t0" "$t1")

log "3b. Windows cross build (WebView2 SDK from NuGet)"
SDK="$WORK/wv2"; mkdir -p "$SDK"
python3 - "$SDK" <<'PY'
import io, json, re, sys, urllib.request, zipfile
sdk = sys.argv[1]
base = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2"
ver = [v for v in json.load(urllib.request.urlopen(f"{base}/index.json"))["versions"] if re.fullmatch(r"[0-9.]+", v)][-1]
z = zipfile.ZipFile(io.BytesIO(urllib.request.urlopen(f"{base}/{ver}/microsoft.web.webview2.{ver}.nupkg").read()))
open(f"{sdk}/WebView2.h", "wb").write(z.read("build/native/include/WebView2.h"))
open(f"{sdk}/version", "w").write(ver)
print("webview2 sdk", ver)
PY
printf '#ifndef TUREEN_EVENTTOKEN_H\n#define TUREEN_EVENTTOKEN_H\ntypedef struct EventRegistrationToken { __int64 value; } EventRegistrationToken;\n#endif\n' > "$SDK/EventToken.h"
WB="$B/win"; mkdir -p "$WB"; cp "$E1/win/"*.c "$E1/win/"*.h "$E1/win/main.cpp" "$WB/"; cp "$EB/index_html.h" "$WB/"
WINLIBS=(-lole32 -lshlwapi -luser32)
x86_64-w64-mingw32-gcc -Os -w -I"$SDK" -c -o "$WB/pal_win.o" "$WB/pal_win.c"
t0=$(secs); x86_64-w64-mingw32-g++ "${BASE[@]}" -I"$SDK" -I"$WB" -o "$WB/e1-cpp.exe" "$WB/main.cpp" "$WB/pal_win.o" "${WIN_LIBS[@]}" "${WINLIBS[@]}"; t1=$(secs); tw=$(dt "$t0" "$t1")
t0=$(secs)
x86_64-w64-mingw32-g++ "${BASE[@]}" "${WIN_OK[@]}" -I"$SDK" -I"$WB" -o "$WB/e1-cpp-hard.exe" "$WB/main.cpp" "$WB/pal_win.o" "${WIN_LIBS[@]}" "${WINLIBS[@]}" 2> "$WB/err.txt" \
  || x86_64-w64-mingw32-g++ "${BASE[@]}" "${WIN_OK[@]}" -I"$SDK" -I"$WB" -o "$WB/e1-cpp-hard.exe" "$WB/main.cpp" "$WB/pal_win.o" "${WIN_LIBS[@]}" "${WINLIBS[@]}" -lssp
t1=$(secs); twh=$(dt "$t0" "$t1")
python3 - "$RES/e1-build.json" "$EB" "$WB" "$tl" "$tlh" "$tw" "$twh" <<'PY'
import json, lzma, os, sys
out, EB, WB, tl, tlh, tw, twh = sys.argv[1], sys.argv[2], sys.argv[3], *map(float, sys.argv[4:])
def sz(p, t):
    d = open(p, "rb").read()
    return {"bytes": len(d), "xz": len(lzma.compress(d, preset=9 | lzma.PRESET_EXTREME)), "build_s": t}
res = {"linux": {"plain": sz(f"{EB}/e1-cpp", tl), "hardened": sz(f"{EB}/e1-cpp-hard", tlh)},
       "windows": {"plain": sz(f"{WB}/e1-cpp.exe", tw), "hardened": sz(f"{WB}/e1-cpp-hard.exe", twh)}}
json.dump(res, open(out, "w"), indent=2); print(json.dumps(res, indent=2))
PY
{ echo "{\"e1-cpp\": $(elfcheck "$EB/e1-cpp"), \"e1-cpp-hard\": $(elfcheck "$EB/e1-cpp-hard"),"
  echo " \"traps-gcc-plain\": $(elfcheck "$T/gcc-plain"), \"traps-gcc-hard\": $(elfcheck "$T/gcc-hard")}"; } > "$RES/elf.json"
cat "$RES/elf.json"
# Windows: the same signs of hardening in the PE files (objdump works on PE).
for e in e1-cpp e1-cpp-hard; do
  printf '%s: ud2 %s, imports with _chk or stack_chk: %s\n' "$e.exe" \
    "$(x86_64-w64-mingw32-objdump -d "$WB/$e.exe" | grep -c $'\tud2' || true)" \
    "$(x86_64-w64-mingw32-objdump -x "$WB/$e.exe" | grep -oE '__\w*(_chk|stack_chk_fail|stack_chk_guard)\w*' | sort -u | tr '\n' ' ')"
done | tee "$RES/pe-check.txt"
for e in mingw-hard; do
  printf 'traps %s.exe: ud2 %s, _chk symbols: %s\n' "$e" "$(x86_64-w64-mingw32-objdump -d "$T/$e.exe" | grep -c $'\tud2' || true)" \
    "$(x86_64-w64-mingw32-objdump -x "$T/$e.exe" | grep -oE '__\w*(_chk|stack_chk_fail|stack_chk_guard)\w*' | sort -u | tr '\n' ' ')"
done | tee -a "$RES/pe-check.txt"

log "3c. E1 runtime, Linux (runs=$RUNS)"
for b in e1-cpp e1-cpp-hard; do
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$E1/measure.py" "$EB/$b" "$RUNS" | tee "$RES/e1-measure-$b.json"
done

log "4. E2 bridge: builds"
X="$B/e2"; mkdir -p "$X"
LIBS=(-lpthread -ldl -lm)
# The drivers (replay.c, bench.c) are built once without hardening; only the
# bridge object changes between variants.
cc -O2 -c "$E2/replay.c" -o "$X/replay.o"; cc -O2 -c "$HERE/bench.c" -o "$X/bench.o"
cpp_variant() {  # name compiler link-mode compile-flags... ; builds replay and bench linked to the bridge
  local name="$1" cxx="$2" mode="$3"; shift 3
  local ld=(); [ "$mode" = hard ] && ld=("${LD_H[@]}")
  "$cxx" -std=c++17 -Wall -Wextra -O2 "$@" -c "$E2/cpp/bridge.cpp" -o "$X/bridge-$name.o"
  for t in replay bench; do "$cxx" -O2 "$@" "${ld[@]}" "$X/$t.o" "$X/bridge-$name.o" -o "$X/$t-$name"; done
}
cpp_variant cpp-gcc-plain g++ plain
cpp_variant cpp-gcc-hard g++ hard "${GCC_H[@]}"
cpp_variant cpp-clang-hard-u clang++ hard "${CLANG_H[@]}" -fsanitize=unsigned-integer-overflow
cpp_variant cpp-libcxx-plain clang++ plain -stdlib=libc++
cpp_variant cpp-libcxx-hard clang++ hard "${LIBCXX_H[@]}"
(cd "$E2/rust" && "$CARGO_HOME/bin/cargo" build -q --release --target-dir "$X/rs")
for t in replay bench; do cc -O2 "$X/$t.o" "$X/rs/release/libtureen_bridge_rs.a" "${LIBS[@]}" -o "$X/$t-rust"; done
mkdir -p "$X/zt"; cp "$E2/zig/"*.zig "$E1/zig/src/tuned.zig" "$X/zt/"
printf '\npub const panic = @import("tuned.zig").panic;\npub const std_options = @import("tuned.zig").std_options;\n' >> "$X/zt/bridge.zig"
(cd "$X" && "$ZIG" build-lib "$E2/zig/bridge.zig" -O ReleaseSafe -fllvm -fcompiler-rt -lc -fPIC -femit-bin="$X/libzig-safe.a")
(cd "$X/zt" && "$ZIG" build-lib bridge.zig -O ReleaseSafe -fllvm -fcompiler-rt -lc -fPIC -femit-bin="$X/libzig-tuned.a")
for z in zig-safe zig-tuned; do for t in replay bench; do cc -O2 "$X/$t.o" "$X/lib$z.a" "${LIBS[@]}" -o "$X/$t-$z"; done; done

log "4b. E2 corpus: C++ libFuzzer + ASan + UBSan, ${FUZZ_SECONDS}s"
clang++ -std=c++17 -g -O1 -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -c "$E2/cpp/bridge.cpp" -o "$X/bridge-fuzz.o"
clang++ -g -O1 -fsanitize=fuzzer,address,undefined -x c "$E2/harness.c" -x none "$X/bridge-fuzz.o" -o "$X/fuzz-cpp"
C="$WORK/corpus"; A="$WORK/crashes"; rm -rf "$C" "$A"; mkdir -p "$C" "$A"
( cd "$WORK" && "$X/fuzz-cpp" "$C" "$E2/seeds" -fork=4 -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 \
    -max_len=65536 -timeout=10 -rss_limit_mb=1500 -max_total_time="$FUZZ_SECONDS" -artifact_prefix="$A/" ) > "$WORK/fuzz.log" 2>&1 || true
tail -3 "$WORK/fuzz.log" | tee "$RES/fuzz-tail.log"
echo "corpus $(ls "$C" | wc -l) files, artifacts $(ls "$A" | wc -l)" | tee -a "$RES/fuzz-tail.log"

log "4c. E2 differential (all variants vs Rust) and throughput"
python3 - "$X" "$C" "$E2/seeds" "$RES/e2.json" <<'PY'
import glob, json, os, subprocess, sys
X, C, seeds, out = sys.argv[1:5]
files = sorted(glob.glob(os.path.join(C, "*")) + glob.glob(os.path.join(seeds, "*")))
def run(impl):
    res, i = {}, 0
    while i < len(files):
        p = subprocess.run([os.path.join(X, f"replay-{impl}")], input="\n".join(files[i:]) + "\n", capture_output=True, text=True)
        lines = p.stdout.splitlines()
        for f, l in zip(files[i:], lines): res[f] = l
        i += len(lines)
        if p.returncode != 0 and i < len(files): res[files[i]] = f"CRASH {p.returncode}"; crashed.setdefault(impl, []).append(files[i]); i += 1
        elif p.returncode == 0: break
    return res
crashed = {}
impls = ["rust", "zig-safe", "zig-tuned", "cpp-gcc-plain", "cpp-gcc-hard", "cpp-clang-hard-u", "cpp-libcxx-plain", "cpp-libcxx-hard"]
R = {k: run(k) for k in impls}
rep = {"inputs": len(files), "differential": {}, "bench": {}}
for k in impls:
    rep["differential"][k] = {"mismatches_vs_rust": sum(1 for f in files if R[k].get(f) != R["rust"].get(f)),
                              "crashes": sum(1 for v in R[k].values() if v.startswith("CRASH"))}
rep["crash_inputs"] = {k: [os.path.relpath(f, os.path.dirname(C)) for f in v] for k, v in crashed.items()}
open(os.path.join(X, "crash-inputs.txt"), "w").write("".join(f + "\n" for v in crashed.values() for f in v))
for k in impls:
    # Inputs that stop a variant are left out of its throughput run (counted in "inputs").
    fs = [f for f in files if f not in crashed.get(k, [])]
    p = subprocess.run([os.path.join(X, f"bench-{k}")], input="\n".join(fs) + "\n", capture_output=True, text=True)
    try:
        rep["bench"][k] = json.loads(p.stdout)
    except ValueError:
        rep["bench"][k] = {"error": p.returncode, "stdout": p.stdout[-300:], "stderr": p.stderr[-500:]}
json.dump(rep, open(out, "w"), indent=2)
print(json.dumps(rep, indent=2))
PY
# Where does a variant stop? Rebuild the bridge with the UBSan runtime (report,
# do not trap) and replay the inputs that stopped any variant.
if [ -s "$X/crash-inputs.txt" ]; then
  clang++ -std=c++17 -g -O1 -D_GLIBCXX_ASSERTIONS -fsanitize=signed-integer-overflow,unsigned-integer-overflow,bounds,shift -fno-sanitize-recover=all \
    -c "$E2/cpp/bridge.cpp" -o "$X/bridge-diag.o"
  clang++ -g -fsanitize=signed-integer-overflow,unsigned-integer-overflow,bounds,shift "$X/replay.o" "$X/bridge-diag.o" -o "$X/replay-diag"
  sort -u "$X/crash-inputs.txt" | while read -r f; do
    echo "== $(basename "$f") ($(stat -c%s "$f") bytes): $(head -c 160 "$f" | tr -c '[:print:]' '.')"
    echo "$f" | UBSAN_OPTIONS=print_stacktrace=1 "$X/replay-diag" 2>&1 >/dev/null | grep -E 'runtime error|#[0-3] ' | sed "s|$E2/||; s|$WORK/||" | head -6 || true
  done | tee "$RES/e2-stops.txt"
fi
log "4d. unsigned wraparound in the bridge: fuzz ${UFUZZ_SECONDS}s with the UBSan runtime reporting it"
# -fsanitize=unsigned-integer-overflow flags wraparound that C++ defines as
# legal. Find where it fires, starting from the corpus above.
clang++ -std=c++17 -g -O1 -D_GLIBCXX_ASSERTIONS -fsanitize=fuzzer-no-link,unsigned-integer-overflow -fno-sanitize-recover=all \
  -c "$E2/cpp/bridge.cpp" -o "$X/bridge-u.o"
clang++ -g -fsanitize=fuzzer,unsigned-integer-overflow -x c "$E2/harness.c" -x none "$X/bridge-u.o" -o "$X/fuzz-u"
UC="$WORK/corpus-u"; UA="$WORK/crashes-u"; rm -rf "$UC" "$UA"; mkdir -p "$UC" "$UA"
( cd "$WORK" && "$X/fuzz-u" "$UC" "$C" "$E2/seeds" -fork=4 -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 \
    -max_len=65536 -timeout=10 -rss_limit_mb=1500 -max_total_time="$UFUZZ_SECONDS" -artifact_prefix="$UA/" ) > "$WORK/fuzz-u.log" 2>&1 || true
{
  echo "artifacts: $(ls "$UA" | wc -l)"
  echo "distinct report sites (count, location, operands normalized):"
  for f in "$UA"/*; do [ -f "$f" ] || continue
    "$X/fuzz-u" "$f" 2>&1 | grep -m1 'runtime error' || true
  done | sed -E 's/: [0-9]+ ([-+*]) [0-9]+ cannot/: A \1 B cannot/' | sort | uniq -c | sort -rn
} | tee "$RES/e2-unsigned.txt"
ls -l "$X"/bridge-*.o "$X"/libzig-*.a | awk '{print $5, $9}' | sed "s|$X/||" | tee "$RES/e2-objects.txt"
log "done"
