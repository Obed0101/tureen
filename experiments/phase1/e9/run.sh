#!/usr/bin/env bash
# E9 on Linux: CLI prototype in C++, Go, Rust and Zig (ADR 0005). Each one
# downloads a signed, zstd-compressed artifact over HTTPS (TLS 1.3, private
# CA), hashes it with BLAKE3, verifies an Ed25519 signature over the hash and
# decompresses it. Measures size, startup, end-to-end time, peak memory,
# clean build time and dependencies; checks that bad signatures and an
# untrusted server are rejected.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e9}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
GO_VERSION="${GO_VERSION:-}"     # empty: latest stable on go.dev
RUNS="${RUNS:-30}"
BLAKE3_VERSION=1.8.9
BLAKE3_SHA256=e5c4e4cc0cf38530aa34ed9db3579e0bcfb8a130029f724196a7e8ec9be69748
GO_BLAKE3=github.com/zeebo/blake3@v0.3.0
GO_ZSTD=github.com/klauspost/compress@v1.20.5
B="$WORK/build"; OUT="$WORK/out"; FIX="$WORK/fixture"
mkdir -p "$WORK" "$RES"

log() { printf '\n== %s\n' "$*"; }
secs() { python3 -c 'import time;print(time.monotonic())'; }
since() { python3 -c "import time;print(round(time.monotonic()-$1,2))"; }
dsize() { du -sb "$1" 2>/dev/null | cut -f1; }
record() { # record <json-file> <key> <value-json>
  python3 - "$@" <<'PY'
import json, os, sys
f, k, v = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
d = json.load(open(f)) if os.path.exists(f) else {}
d[k] = v
json.dump(d, open(f, "w"), indent=2)
PY
}

deps() {
  log "system dependencies"
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential pkg-config libssl-dev libzstd-dev zlib1g-dev time zstd openssl curl ca-certificates \
    xz-utils python3 binutils >/dev/null
  {
    echo "date: $(date -u +%FT%TZ)"
    uname -sr | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/'
    grep -E '^PRETTY_NAME=' /etc/os-release || true
    echo "cpus: $(nproc)"; free -m | sed -n 2p
    echo "c++: $(c++ --version | head -1)"
    echo "openssl: $(openssl version)"
    echo "libzstd: $(pkg-config --modversion libzstd)"
  } | tee "$RES/probe.txt"
}

toolchains() {
  log "toolchains"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
    RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null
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
path = os.path.join(work, "go.tar.gz")
open(path, "wb").write(data)
with tarfile.open(path) as t:
    t.extractall(work, filter="data")
PY
  fi
  if [ ! -f "$WORK/blake3/c/blake3.h" ]; then
    curl -sSfL "https://github.com/BLAKE3-team/BLAKE3/archive/refs/tags/$BLAKE3_VERSION.tar.gz" -o "$WORK/blake3.tgz"
    echo "$BLAKE3_SHA256  $WORK/blake3.tgz" | sha256sum -c -
    mkdir -p "$WORK/blake3"; tar -xzf "$WORK/blake3.tgz" -C "$WORK/blake3" --strip-components=1
  fi
  local ZIG; ZIG="$(cat "$WORK/zig.path")"
  python3 - "$RES/toolchains.json" <<PY
import json, sys
json.dump({
  "rust": {"version": "$("$CARGO_HOME/bin/rustc" -V)", "bytes": $(( $(dsize "$RUSTUP_HOME") + $(dsize "$CARGO_HOME") ))},
  "zig": {"version": "$("$ZIG" version)", "bytes": $(dsize "$(dirname "$ZIG")")},
  "go": {"version": "$("$WORK/go/bin/go" version)", "bytes": $(dsize "$WORK/go")},
  "c++": "$(c++ --version | head -1)",
  "blake3_c": "$BLAKE3_VERSION"
}, open(sys.argv[1], "w"), indent=2)
PY
  cat "$RES/toolchains.json"
}

# Hardened C++ flags (ADR 0004), size-oriented like the other builds.
HARD=(-Os -D_FORTIFY_SOURCE=3 -D_GLIBCXX_ASSERTIONS -fstack-protector-strong
      -fstack-clash-protection -fcf-protection=full -ftrivial-auto-var-init=zero -fPIE)
LDHARD=(-pie -Wl,-z,relro,-z,now,-z,noexecstack -Wl,--as-needed -Wl,--gc-sections -s)

build_cpp() {
  log "build C++"
  local C="$WORK/blake3/c" t o=() f
  mkdir -p "$B/cpp" "$OUT"
  t=$(secs)
  for f in blake3 blake3_dispatch blake3_portable; do
    cc -c "${HARD[@]}" -flto=auto -ffunction-sections -fdata-sections "$C/$f.c" -o "$B/cpp/$f.o"; o+=("$B/cpp/$f.o")
  done
  for f in sse2 sse41 avx2 avx512; do
    cc -c "$C/blake3_${f}_x86-64_unix.S" -o "$B/cpp/$f.o"; o+=("$B/cpp/$f.o")
  done
  c++ -c -std=c++17 -Wall -Wextra "${HARD[@]}" -flto=auto -ffunction-sections -fdata-sections \
    -I"$C" "$HERE/cpp/main.cpp" -o "$B/cpp/main.o"
  # Dynamic: system OpenSSL and libzstd shared libraries.
  c++ "${HARD[@]}" -flto=auto "$B/cpp/main.o" "${o[@]}" -lssl -lcrypto -lzstd "${LDHARD[@]}" -o "$OUT/cpp-dyn"
  record "$RES/build-times.json" "cpp_dyn_clean" "$(since "$t")"
  # Static: OpenSSL and libzstd linked in; only glibc stays dynamic, like the
  # Rust build.
  t=$(secs)
  c++ "${HARD[@]}" -flto=auto "$B/cpp/main.o" "${o[@]}" -Wl,-Bstatic -lssl -lcrypto -lzstd -lz -Wl,-Bdynamic \
    "${LDHARD[@]}" -o "$OUT/cpp-static"
  record "$RES/build-times.json" "cpp_static_link" "$(since "$t")"
  # Fixture helper: BLAKE3's own example program (hex digest of stdin).
  cc -O2 -I"$C" "$C/example.c" "$C/blake3.c" "$C/blake3_dispatch.c" "$C/blake3_portable.c" \
    -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_AVX512 -o "$B/b3"
}

build_go() {
  log "build Go"
  export PATH="$WORK/go/bin:$PATH" GOPATH="$WORK/gopath" GOMODCACHE="$WORK/gopath/pkg/mod" GOFLAGS=-trimpath CGO_ENABLED=0
  mkdir -p "$B/go"; cp "$HERE/go/main.go" "$B/go/"
  (cd "$B/go" && go mod init tureen.invalid/e9 && go get "$GO_BLAKE3" "$GO_ZSTD" && go mod tidy)
  cp "$B/go/go.mod" "$B/go/go.sum" "$RES/"
  local t; export GOCACHE="$B/go-cache"; rm -rf "$GOCACHE"
  t=$(secs)
  (cd "$B/go" && go build -ldflags="-s -w" -o "$OUT/go")
  record "$RES/build-times.json" "go_clean" "$(since "$t")"
  (cd "$B/go" && go list -m all) > "$RES/go-modules.txt"
}

build_rust() {
  log "build Rust"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  unset RUSTC_WRAPPER CARGO_BUILD_TARGET
  local C="$CARGO_HOME/bin/cargo" t
  mkdir -p "$B/rust"; cp -r "$HERE/rust/." "$B/rust/"
  export CARGO_TARGET_DIR="$B/rust/target"
  (cd "$B/rust" && "$C" fetch -q)
  rm -rf "$CARGO_TARGET_DIR"
  t=$(secs)
  (cd "$B/rust" && "$C" build -q --offline --release)
  record "$RES/build-times.json" "rust_clean" "$(since "$t")"
  cp "$CARGO_TARGET_DIR/release/tureen-e9" "$OUT/rust"
  cp "$B/rust/Cargo.lock" "$RES/Cargo.lock"
}

build_zig() {
  log "build Zig"
  local ZIG; ZIG="$(cat "$WORK/zig.path")"
  export ZIG_GLOBAL_CACHE_DIR="$B/zig-global" ZIG_LOCAL_CACHE_DIR="$B/zig-local"
  rm -rf "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"
  local t; t=$(secs)
  (cd "$HERE/zig" && "$ZIG" build-exe main.zig -O ReleaseSafe -fstrip -femit-bin="$OUT/zig")
  record "$RES/build-times.json" "zig_releasesafe_clean" "$(since "$t")"
  rm -f "$OUT"/*.o
}

fixture() {
  log "fixture: payload, signature, private CA, HTTPS server"
  rm -rf "$FIX"; mkdir -p "$FIX/www"
  # 4 MiB of deterministic, compressible text.
  python3 - "$FIX/payload.bin" <<'PY'
import random, sys
r = random.Random(9)
words = [bytes(r.choice(b"abcdefghijklmnopqrstuvwxyz") for _ in range(r.randint(2, 9))) for _ in range(5000)]
out = bytearray()
while len(out) < 4 << 20:
    out += b" ".join(r.choice(words) for _ in range(12)) + b"\n"
open(sys.argv[1], "wb").write(out[: 4 << 20])
PY
  zstd -q -19 "$FIX/payload.bin" -o "$FIX/www/payload.zst"
  "$B/b3" < "$FIX/www/payload.zst" | head -c 64 > "$FIX/digest.hex"
  python3 -c "import sys;open(sys.argv[2],'wb').write(bytes.fromhex(open(sys.argv[1]).read().strip()))" "$FIX/digest.hex" "$FIX/digest.bin"
  openssl genpkey -algorithm ed25519 -out "$FIX/sign.key" 2>/dev/null
  openssl pkey -in "$FIX/sign.key" -pubout -outform DER | tail -c 32 | python3 -c "import sys;print(sys.stdin.buffer.read().hex())" > "$FIX/pub.hex"
  openssl pkeyutl -sign -rawin -inkey "$FIX/sign.key" -in "$FIX/digest.bin" -out "$FIX/sig.bin"
  python3 -c "import sys;print(open(sys.argv[1],'rb').read().hex())" "$FIX/sig.bin" > "$FIX/sig.hex"
  # A bad signature: one bit flipped.
  python3 -c "import sys;b=bytearray(open(sys.argv[1],'rb').read());b[0]^=1;print(b.hex())" "$FIX/sig.bin" > "$FIX/badsig.hex"
  # Private CA (ECDSA P-256) and a server certificate for localhost; a second
  # CA that did not sign the server certificate.
  for ca in ca other; do
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 -subj "/CN=e9 $ca" \
      -keyout "$FIX/$ca.key" -out "$FIX/$ca.pem" -addext basicConstraints=critical,CA:TRUE \
      -addext keyUsage=critical,keyCertSign 2>/dev/null
  done
  openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=localhost" \
    -keyout "$FIX/server.key" -out "$FIX/server.csr" 2>/dev/null
  printf 'subjectAltName=DNS:localhost\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n' > "$FIX/ext.cnf"
  openssl x509 -req -in "$FIX/server.csr" -CA "$FIX/ca.pem" -CAkey "$FIX/ca.key" -CAcreateserial \
    -days 2 -extfile "$FIX/ext.cnf" -out "$FIX/server.pem" 2>/dev/null
  cat > "$FIX/server.py" <<'PY'
import functools, http.server, ssl, sys
fix = sys.argv[1]
class H(http.server.SimpleHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.minimum_version = ssl.TLSVersion.TLSv1_3
ctx.load_cert_chain(fix + "/server.pem", fix + "/server.key")
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 8443), functools.partial(H, directory=fix + "/www"))
srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
srv.serve_forever()
PY
  python3 "$FIX/server.py" "$FIX" & echo $! > "$FIX/server.pid"
  for _ in $(seq 50); do curl -sf --cacert "$FIX/ca.pem" https://localhost:8443/payload.zst -o /dev/null && break; sleep 0.2; done
}

measure() {
  log "measure (runs=$RUNS)"
  python3 "$HERE/measure.py" "$OUT" "$FIX" "$RES/measure.json" "$RUNS"
}

case "${1:-all}" in
  all|quick)
    [ "${1:-all}" = quick ] && RUNS=3
    deps; toolchains
    rm -rf "$B" "$OUT"; mkdir -p "$B" "$OUT"
    rm -f "$RES/build-times.json"
    build_cpp; build_go; build_rust; build_zig
    fixture
    measure
    kill "$(cat "$FIX/server.pid")" 2>/dev/null || true
    python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
    log "done" ;;
  *) echo "usage: $0 [all|quick]" >&2; exit 2 ;;
esac
