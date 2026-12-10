#!/usr/bin/env bash
# E2, second round: fuzz the C++ and Go ports of the bridge (SPEC.md) for the
# same time budget as the Zig and Rust run, then compare the responses of all
# four implementations (differential check).
# - C++: libFuzzer + AddressSanitizer + UndefinedBehaviorSanitizer, through
#   the shared harness.c.
# - Go: native coverage-guided fuzzing (go test -fuzz), the standard Go tool.
#   Go code is memory-safe without unsafe; a Go panic is a finding.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e2}"
RES="${RES:-$HERE/results/cpp-go}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
GO_VERSION="${GO_VERSION:-}"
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
  RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null 2>&1
fi
python3 - "$ZIG_VERSION" "$GO_VERSION" "$WORK" <<'PY'
import hashlib, json, os, platform, sys, tarfile, urllib.request
zver, gver, work = sys.argv[1:4]
m = platform.machine()
if not os.path.exists(os.path.join(work, "zig.path")):
    e = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))[zver][f"{m}-linux"]
    d = urllib.request.urlopen(e["tarball"]).read()
    if hashlib.sha256(d).hexdigest() != e["shasum"]: sys.exit("zig checksum mismatch")
    open(os.path.join(work, "zig.tar.xz"), "wb").write(d)
    tarfile.open(os.path.join(work, "zig.tar.xz")).extractall(os.path.join(work, "zig"), filter="data")
    z = next(os.path.join(r, "zig") for r, _, fs in os.walk(os.path.join(work, "zig")) if "zig" in fs)
    open(os.path.join(work, "zig.path"), "w").write(z)
if not os.path.exists(os.path.join(work, "go/bin/go")):
    arch = {"x86_64": "amd64", "aarch64": "arm64"}[m]
    rel = next(r for r in json.load(urllib.request.urlopen("https://go.dev/dl/?mode=json")) if r["stable"] and (not gver or r["version"] == "go" + gver))
    f = next(f for f in rel["files"] if f["os"] == "linux" and f["arch"] == arch and f["kind"] == "archive")
    d = urllib.request.urlopen("https://go.dev/dl/" + f["filename"]).read()
    if hashlib.sha256(d).hexdigest() != f["sha256"]: sys.exit("go checksum mismatch")
    open(os.path.join(work, "go.tar.gz"), "wb").write(d)
    tarfile.open(os.path.join(work, "go.tar.gz")).extractall(work, filter="data")
PY
ZIG="$(cat "$WORK/zig.path")"; GO="$WORK/go/bin/go"
export GOCACHE="$WORK/go-cache" GOMODCACHE="$WORK/go-mod" GOFLAGS= GOTOOLCHAIN=local
echo "rust: $("$CARGO_HOME/bin/rustc" -V), zig: $("$ZIG" version), go: $("$GO" version), c++: $(clang++ --version | head -1)"

log "build"
B="$WORK/build-cg"; rm -rf "$B"; mkdir -p "$B"
unset RUSTC_WRAPPER CARGO_BUILD_TARGET
LIBS="-lpthread -ldl -lm"
CXXF="-std=c++17 -Wall -Wextra"
clang++ $CXXF -g -O1 -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined -c "$HERE/cpp/bridge.cpp" -o "$B/bridge-cpp-fuzz.o"
clang++ -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -x c "$HERE/harness.c" -x none "$B/bridge-cpp-fuzz.o" -o "$B/fuzz-cpp"
clang++ $CXXF -O2 -c "$HERE/cpp/bridge.cpp" -o "$B/bridge-cpp.o"
clang++ -O2 -x c "$HERE/replay.c" -x none "$B/bridge-cpp.o" -o "$B/replay-cpp"
(cd "$HERE/go" && "$GO" vet . && "$GO" build -buildmode=c-archive -trimpath -o "$B/libbridge-go.a" .)
clang -O2 "$HERE/replay.c" "$B/libbridge-go.a" $LIBS -o "$B/replay-go"
(cd "$HERE/rust" && "$CARGO_HOME/bin/cargo" build -q --release --target-dir "$B/rs-plain")
clang -O2 "$HERE/replay.c" "$B/rs-plain/release/libtureen_bridge_rs.a" $LIBS -o "$B/replay-rust"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
(cd "$B" && "$ZIG" build-lib "$HERE/zig/bridge.zig" -O ReleaseSafe -fllvm -fcompiler-rt -lc -fPIC -femit-bin="$B/libzig-plain.a")
clang -O2 "$HERE/replay.c" "$B/libzig-plain.a" $LIBS -o "$B/replay-zig"

log "seed sanity check"
for impl in cpp go rust zig; do
  ls "$HERE"/seeds/* | "$B/replay-$impl" | python3 -c 'import sys; [print(bytes.fromhex(l.strip()).decode("utf-8","replace")) for l in sys.stdin]' > "$RES/seeds-$impl.txt"
done
for impl in cpp go zig; do
  if cmp -s "$RES/seeds-rust.txt" "$RES/seeds-$impl.txt"; then echo "$impl: seed responses identical to rust"; else echo "$impl: SEED RESPONSES DIFFER"; diff "$RES/seeds-rust.txt" "$RES/seeds-$impl.txt" || true; fi
done

log "fuzz C++ (${FUZZ_SECONDS}s, $FORKS forks)"
C="$WORK/corpus-cpp" A="$WORK/crashes-cpp"; rm -rf "$C" "$A"; mkdir -p "$C" "$A"
( cd "$WORK" && "$B/fuzz-cpp" "$C" "$HERE/seeds" -fork="$FORKS" -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 \
    -max_len=65536 -timeout=10 -rss_limit_mb=1500 -max_total_time="$FUZZ_SECONDS" \
    -artifact_prefix="$A/" -print_final_stats=1 ) > "$WORK/fuzz-cpp.log" 2>&1 || true
{ grep -E 'INFO: Loaded|inline 8-bit|^#[0-9]+' "$WORK/fuzz-cpp.log" | head -3; echo "..."; tail -15 "$WORK/fuzz-cpp.log"; } > "$RES/fuzz-cpp.log"
echo "cpp: corpus $(ls "$C" | wc -l) files, artifacts $(ls "$A" | wc -l)"

log "fuzz Go (${FUZZ_SECONDS}s, $FORKS workers)"
rm -rf "$HERE/go/testdata"
(cd "$HERE/go" && GOMAXPROCS="$FORKS" "$GO" test -run '^$' -fuzz '^FuzzHandle$' -fuzztime "${FUZZ_SECONDS}s" -parallel "$FORKS" \
   -test.fuzzcachedir "$WORK/go-fuzz-corpus") > "$WORK/fuzz-go.log" 2>&1 && echo "go fuzz: exit 0" || echo "go fuzz: exit $?"
{ head -5 "$WORK/fuzz-go.log"; echo "..."; tail -20 "$WORK/fuzz-go.log"; } > "$RES/fuzz-go.log"
mkdir -p "$RES/go-crashers"; cp -r "$HERE/go/testdata/fuzz/FuzzHandle/." "$RES/go-crashers/" 2>/dev/null || true
echo "go: corpus $(find "$WORK/go-fuzz-corpus" -type f | wc -l) files, failing inputs $(ls "$RES/go-crashers" | wc -l)"
# Go corpus entries are "go test fuzz v1" files; decode them to raw inputs for the differential check.
python3 - "$WORK/go-fuzz-corpus" "$WORK/corpus-go" <<'PY'
import os, sys
src, dst = sys.argv[1:3]
SIMPLE = {"a": 7, "b": 8, "f": 12, "n": 10, "r": 13, "t": 9, "v": 11, "\\": 92, "'": 39, '"': 34}
def go_unquote(q):
    """Decode a Go interpreted string literal (strconv.Quote output) to bytes."""
    assert q[0] == '"' and q[-1] == '"'
    s, out, i = q[1:-1], bytearray(), 0
    while i < len(s):
        c = s[i]
        if c != "\\":
            out += c.encode("utf-8"); i += 1; continue
        e = s[i + 1]
        if e in SIMPLE: out.append(SIMPLE[e]); i += 2
        elif e == "x": out.append(int(s[i + 2:i + 4], 16)); i += 4
        elif e == "u": out += chr(int(s[i + 2:i + 6], 16)).encode("utf-8", "surrogatepass"); i += 6
        elif e == "U": out += chr(int(s[i + 2:i + 10], 16)).encode("utf-8", "surrogatepass"); i += 10
        elif e in "01234567": out.append(int(s[i + 1:i + 4], 8)); i += 4
        else: raise ValueError("bad escape " + e)
    return bytes(out)
os.makedirs(dst, exist_ok=True)
n = 0
for root, _, files in os.walk(src):
    for f in files:
        lines = open(os.path.join(root, f), encoding="utf-8").read().splitlines()
        if len(lines) >= 2 and lines[0] == "go test fuzz v1" and lines[1].startswith("[]byte(") and lines[1].endswith(")"):
            open(os.path.join(dst, f"{n:06d}"), "wb").write(go_unquote(lines[1][len("[]byte("):-1])); n += 1
print("decoded go corpus:", n)
PY

log "crash triage (C++)"
python3 - "$B" "$WORK" "$RES/crashes.json" <<'PY'
import base64, glob, json, os, subprocess, sys
B, W, out = sys.argv[1:4]
items = []
for f in sorted(glob.glob(os.path.join(W, "crashes-cpp", "*"))):
    data = open(f, "rb").read()
    r = subprocess.run([os.path.join(B, "fuzz-cpp"), f], capture_output=True, text=True, errors="replace", timeout=120)
    lines = [l for l in r.stderr.splitlines() if l.strip()]
    key = next((l for l in lines if "ERROR:" in l or "runtime error" in l or "SUMMARY" in l), lines[-1] if lines else "")
    items.append({"file": os.path.basename(f), "kind": os.path.basename(f).split("-")[0], "size": len(data),
                  "input_b64": base64.b64encode(data[:4096]).decode(), "summary": key[:300], "stderr_head": "\n".join(lines[:40])[:6000]})
json.dump({"cpp": items}, open(out, "w"), indent=2)
print("cpp", len(items), "artifacts")
for it in items[:10]: print("  ", it["kind"], it["size"], it["summary"])
PY

log "differential check (C++ and Go corpora, earlier seeds; four implementations)"
python3 - "$B" "$WORK" "$HERE/seeds" "$RES/differential.json" <<'PY'
import base64, glob, json, os, subprocess, sys
B, W, seeds, out = sys.argv[1:5]
files = sorted(set(glob.glob(os.path.join(W, "corpus-cpp", "*")) + glob.glob(os.path.join(W, "corpus-go", "*")) + glob.glob(os.path.join(seeds, "*"))))
def run(impl, fs):
    res, i = {}, 0
    while i < len(fs):
        p = subprocess.run([os.path.join(B, f"replay-{impl}")], input="\n".join(fs[i:]) + "\n", capture_output=True, text=True)
        lines = p.stdout.splitlines()
        for f, l in zip(fs[i:], lines): res[f] = l
        i += len(lines)
        if p.returncode != 0 and i < len(fs):
            res[fs[i]] = "CRASH"; i += 1
        elif p.returncode == 0:
            break
    return res
impls = ["rust", "zig", "cpp", "go"]
R = {k: run(k, files) for k in impls}
dec = lambda h: h if h == "CRASH" or h is None else bytes.fromhex(h).decode("utf-8", "replace")[:300]
rep = {"inputs": len(files)}
for k in impls[1:]:
    mism = [f for f in files if R["rust"].get(f) != R[k].get(f)]
    rep[f"{k}_vs_rust_mismatches"] = len(mism)
    rep[f"{k}_examples"] = [{"input_b64": base64.b64encode(open(f, "rb").read()[:2048]).decode(), "rust": dec(R["rust"].get(f)), k: dec(R[k].get(f))} for f in mism[:10]]
for k in impls:
    rep[f"{k}_crashes"] = sum(1 for v in R[k].values() if v == "CRASH")
json.dump(rep, open(out, "w"), indent=2)
print(json.dumps({k: v for k, v in rep.items() if "examples" not in k}))
PY

log "code size"
python3 - "$HERE" "$RES/code.json" <<'PY'
import json, os, sys
H, out = sys.argv[1:3]
def loc(f, pre=("//",)):
    return sum(1 for l in open(f) if l.strip() and not l.strip().startswith(pre))
res = {"loc": {"rust": loc(os.path.join(H, "rust/src/lib.rs")), "zig": loc(os.path.join(H, "zig/bridge.zig")),
               "cpp": loc(os.path.join(H, "cpp/bridge.cpp")), "go": loc(os.path.join(H, "go/bridge.go")),
               "go_c_abi": loc(os.path.join(H, "go/capi.go"))}}
json.dump(res, open(out, "w"), indent=2); print(res)
PY
log "done"
