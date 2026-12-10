#!/usr/bin/env bash
# E2: fuzz the same bridge (SPEC.md) written in Zig (ReleaseSafe) and in safe
# Rust, with libFuzzer + AddressSanitizer through one C-ABI harness, for the
# same time budget each; triage crashes; then compare both implementations'
# responses on the union of the corpora (differential check).
# Coverage: Rust via rustc sancov flags (as cargo-fuzz does, ASan needs
# nightly so Rust code is not ASan-instrumented); Zig via bitcode + clang
# (coverage + ASan on the Zig code, in addition to its ReleaseSafe checks).
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e2}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
FUZZ_SECONDS="${FUZZ_SECONDS:-1200}"
FORKS="${FORKS:-4}"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  clang curl ca-certificates xz-utils python3 >/dev/null
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends libclang-rt-dev >/dev/null 2>&1 \
  || sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends "libclang-rt-$(clang -dumpversion | cut -d. -f1)-dev" >/dev/null
echo "clang: $(clang --version | head -1)"

log "toolchains"
export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
  curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
  sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null 2>&1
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
ZIG="$(cat "$WORK/zig.path")"
echo "rust: $("$CARGO_HOME/bin/rustc" -V), zig: $("$ZIG" version)"

log "build"
B="$WORK/build"; rm -rf "$B"; mkdir -p "$B"
unset RUSTC_WRAPPER CARGO_BUILD_TARGET
SANCOV="-C passes=sancov-module -C llvm-args=-sanitizer-coverage-level=4 -C llvm-args=-sanitizer-coverage-inline-8bit-counters -C llvm-args=-sanitizer-coverage-pc-table -C llvm-args=-sanitizer-coverage-trace-compares"
(cd "$HERE/rust" && CARGO_TARGET_DIR="$B/rs-fuzz" RUSTFLAGS="$SANCOV" "$CARGO_HOME/bin/cargo" build -q --release)
(cd "$HERE/rust" && CARGO_TARGET_DIR="$B/rs-plain" "$CARGO_HOME/bin/cargo" build -q --release)
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
# Zig's own -ffuzz instrumentation emits PC tables libFuzzer rejects ("size of
# coverage PC tables does not match"), so emit LLVM bitcode and let Zig's
# bundled clang (same LLVM version) add libFuzzer coverage and ASan.
(cd "$B" && "$ZIG" build-obj "$HERE/zig/bridge.zig" -O ReleaseSafe -fllvm -fno-stack-check -lc -fPIC \
  -fno-emit-bin -femit-llvm-bc="$B/bridge-zig.bc")
(cd "$B" && "$ZIG" cc -c -O1 -fPIC -fsanitize=fuzzer-no-link,address "$B/bridge-zig.bc" -o "$B/bridge-zig-fuzz.o")
(cd "$B" && "$ZIG" build-lib "$HERE/zig/bridge.zig" -O ReleaseSafe -fllvm -fcompiler-rt -lc -fPIC -femit-bin="$B/libzig-plain.a")
LIBS="-lpthread -ldl -lm"
clang -g -O1 -fsanitize=fuzzer,address "$HERE/harness.c" "$B/rs-fuzz/release/libtureen_bridge_rs.a" $LIBS -o "$B/fuzz-rust"
clang -g -O1 -fsanitize=fuzzer,address "$HERE/harness.c" "$B/bridge-zig-fuzz.o" $LIBS -o "$B/fuzz-zig"
clang -O2 "$HERE/replay.c" "$B/rs-plain/release/libtureen_bridge_rs.a" $LIBS -o "$B/replay-rust"
clang -O2 "$HERE/replay.c" "$B/libzig-plain.a" $LIBS -o "$B/replay-zig"

log "seed sanity check"
for impl in rust zig; do
  ls "$HERE"/seeds/* | "$B/replay-$impl" | python3 -c 'import sys; [print(bytes.fromhex(l.strip()).decode("utf-8","replace")) for l in sys.stdin]' > "$RES/seeds-$impl.txt"
done
cat "$RES/seeds-rust.txt"
if cmp -s "$RES/seeds-rust.txt" "$RES/seeds-zig.txt"; then echo "seed responses identical"; else echo "SEED RESPONSES DIFFER"; diff "$RES/seeds-rust.txt" "$RES/seeds-zig.txt" || true; fi

log "fuzz (${FUZZ_SECONDS}s each, $FORKS forks)"
for impl in rust zig; do
  C="$WORK/corpus-$impl" A="$WORK/crashes-$impl"
  rm -rf "$C" "$A"; mkdir -p "$C" "$A"
  ( cd "$WORK" && "$B/fuzz-$impl" "$C" "$HERE/seeds" -fork="$FORKS" -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 \
      -max_len=65536 -timeout=10 -rss_limit_mb=1500 -max_total_time="$FUZZ_SECONDS" \
      -artifact_prefix="$A/" -print_final_stats=1 ) > "$WORK/fuzz-$impl.log" 2>&1 || true
  grep -E 'INFO: Loaded|inline 8-bit|^#[0-9]+' "$WORK/fuzz-$impl.log" | head -3 > "$RES/fuzz-$impl.log"
  echo "..." >> "$RES/fuzz-$impl.log"
  tail -15 "$WORK/fuzz-$impl.log" >> "$RES/fuzz-$impl.log"
  echo "$impl: corpus $(ls "$C" | wc -l) files, artifacts $(ls "$A" | wc -l)"
done

log "crash triage"
python3 - "$B" "$WORK" "$RES/crashes.json" <<'PY'
import base64, glob, json, os, subprocess, sys
B, W, out = sys.argv[1:4]
res = {}
for impl in ["rust", "zig"]:
    items = []
    for f in sorted(glob.glob(os.path.join(W, f"crashes-{impl}", "*"))):
        data = open(f, "rb").read()
        r = subprocess.run([os.path.join(B, f"fuzz-{impl}"), f], capture_output=True, text=True, errors="replace", timeout=120)
        lines = [l for l in r.stderr.splitlines() if l.strip()]
        key = next((l for l in lines if "ERROR:" in l or "panic" in l.lower() or "SUMMARY" in l), lines[-1] if lines else "")
        items.append({"file": os.path.basename(f), "kind": os.path.basename(f).split("-")[0], "size": len(data),
                      "input_b64": base64.b64encode(data[:4096]).decode(), "summary": key[:300],
                      "stderr_head": "\n".join(lines[:40])[:6000]})
    res[impl] = items
json.dump(res, open(out, "w"), indent=2)
for impl, items in res.items():
    print(impl, len(items), "artifacts")
    for it in items[:10]:
        print("  ", it["kind"], it["size"], it["summary"])
PY

log "differential check (union of corpora)"
python3 - "$B" "$WORK" "$HERE/seeds" "$RES/differential.json" <<'PY'
import base64, glob, json, os, subprocess, sys
B, W, seeds, out = sys.argv[1:5]
files = sorted(set(glob.glob(os.path.join(W, "corpus-*", "*")) + glob.glob(os.path.join(seeds, "*"))))
def run(impl, fs):
    """Responses per file; a crash of the replay tool marks that file and continues."""
    res, i = {}, 0
    while i < len(fs):
        p = subprocess.run([os.path.join(B, f"replay-{impl}")], input="\n".join(fs[i:]) + "\n",
                           capture_output=True, text=True)
        lines = p.stdout.splitlines()
        for f, l in zip(fs[i:], lines):
            res[f] = l
        i += len(lines)
        if p.returncode != 0 and i < len(fs):
            res[fs[i]] = "CRASH"
            i += 1
        elif p.returncode == 0:
            break
    return res
r, z = run("rust", files), run("zig", files)
mism = [f for f in files if r.get(f) != z.get(f)]
dec = lambda h: h if h == "CRASH" or h is None else bytes.fromhex(h).decode("utf-8", "replace")[:300]
rep = {"inputs": len(files), "mismatches": len(mism),
       "rust_crashes": sum(1 for v in r.values() if v == "CRASH"), "zig_crashes": sum(1 for v in z.values() if v == "CRASH"),
       "examples": [{"input_b64": base64.b64encode(open(f, "rb").read()[:2048]).decode(), "rust": dec(r.get(f)), "zig": dec(z.get(f))}
                    for f in mism[:20]]}
json.dump(rep, open(out, "w"), indent=2)
print(json.dumps({k: v for k, v in rep.items() if k != "examples"}))
for e in rep["examples"][:5]:
    print(" rust:", e["rust"][:150]); print("  zig:", e["zig"][:150])
PY

log "code size"
python3 - "$HERE" "$B" "$RES/code.json" <<'PY'
import json, os, sys
H, B, out = sys.argv[1:4]
def loc(f):
    return sum(1 for l in open(f) if l.strip() and not l.strip().startswith(("//", "///", "//!")))
res = {"loc": {"rust": loc(os.path.join(H, "rust/src/lib.rs")), "zig": loc(os.path.join(H, "zig/bridge.zig"))}}
json.dump(res, open(out, "w"), indent=2); print(res)
PY
log "done"
