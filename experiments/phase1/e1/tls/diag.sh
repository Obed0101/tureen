#!/usr/bin/env bash
# Find where the 256 KiB thread-local block in Zig ReleaseSafe binaries comes
# from, and try panic-handler variants that keep safety checks.
# Usage: ./diag.sh   (Linux builder; writes results/ next to this script)
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
E1="$(dirname "$HERE")"
WORK="${WORK:-/var/tmp/tureen-tls}"; RES="$HERE/results"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
mkdir -p "$WORK" "$RES"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  libwebkit2gtk-4.1-dev build-essential pkg-config xz-utils python3 binutils >/dev/null
python3 - "$ZIG_VERSION" "$WORK" <<'PY'
import hashlib, json, sys, tarfile, urllib.request, os
ver, work = sys.argv[1], sys.argv[2]
e = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))[ver]["x86_64-linux"]
d = urllib.request.urlopen(e["tarball"]).read()
assert hashlib.sha256(d).hexdigest() == e["shasum"], "checksum"
open(f"{work}/zig.tar.xz", "wb").write(d)
tarfile.open(f"{work}/zig.tar.xz").extractall(f"{work}/zig", filter="data")
PY
ZIG="$(find "$WORK/zig" -maxdepth 2 -name zig -type f | head -1)"; ZLIB="$(dirname "$ZIG")/lib"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zg" ZIG_LOCAL_CACHE_DIR="$WORK/zl"
libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"
L="$(pkg-config --libs-only-l $libs)"; LP="$(pkg-config --libs-only-L $libs)"; multi="/usr/lib/$(gcc -dumpmachine)"
B="$WORK/b"; rm -rf "$B"; mkdir -p "$B"; cp "$E1/zig/src/main.zig" "$E1/zig/src/tuned.zig" "$E1/web/index.html" "$B/"

{
echo "zig: $("$ZIG" version)"
echo; echo "== thread-local globals in the LLVM IR (ReleaseSafe)"
(cd "$B" && "$ZIG" build-exe main.zig -O ReleaseSafe -lc -L"$multi" $LP $L -fno-emit-bin -femit-llvm-ir="$B/safe.ll") 2>&1 | tail -5
grep -E '^@[^ ]+ = .*thread_local' "$B/safe.ll" | cut -c1-300
echo; echo "== threadlocal declarations in lib/std"
grep -rn --include='*.zig' -E '^\s*(pub )?threadlocal var' "$ZLIB/std" | sed "s|$ZLIB/||" | head -60
echo; echo "== std.debug panic namespaces"
grep -n -E '^pub (const|fn) [A-Za-z_]*(panic|Panic)' "$ZLIB/std/debug.zig" "$ZLIB"/std/debug/*.zig 2>/dev/null | sed "s|$ZLIB/||"
echo; echo "== std.Options fields about signals and stack traces"
sed -n '/enable_segfault_handler: bool/,/signal_stack_size:/p' "$ZLIB/std/std.zig"
grep -n -B2 -A12 'fn maybeAttachSignalStack' "$ZLIB/std/Thread.zig"
grep -n -A3 'default_enable_segfault_handler' "$ZLIB/std/debug.zig" | head -12
} > "$RES/diag.txt" 2>&1
cat "$RES/diag.txt"

# Variants: each appends declarations to main.zig and keeps -O ReleaseSafe.
declare -A V
V[default]=''
V[simple_panic]='pub const panic = std.debug.simple_panic;'
V[trap_panic]='pub const panic = std.debug.FullPanic(trapPanic);
fn trapPanic(msg: []const u8, ra: ?usize) noreturn { _ = msg; _ = ra; @trap(); }'
V[no_sigstack]='pub const std_options: std.Options = .{ .signal_stack_size = null };'
V[no_segv]='pub const std_options: std.Options = .{ .enable_segfault_handler = false };'
V[no_segv_simple]='pub const panic = std.debug.simple_panic;
pub const std_options: std.Options = .{ .enable_segfault_handler = false };'
V[no_segv_trap]='pub const panic = std.debug.FullPanic(trapPanic);
fn trapPanic(msg: []const u8, ra: ?usize) noreturn { _ = msg; _ = ra; @trap(); }
pub const std_options: std.Options = .{ .enable_segfault_handler = false };'
V[tuned]='pub const panic = @import("tuned.zig").panic;
pub const std_options = @import("tuned.zig").std_options;'
VARIANTS="default simple_panic trap_panic no_sigstack no_segv no_segv_simple no_segv_trap tuned"
{
printf '%-16s %10s %8s %s\n' variant bytes xz tls
for v in $VARIANTS; do
  d="$B/$v"; mkdir -p "$d"; cp "$B/main.zig" "$B/tuned.zig" "$B/index.html" "$d/"; printf '\n%s\n' "${V[$v]}" >> "$d/main.zig"
  if (cd "$d" && "$ZIG" build-exe main.zig -O ReleaseSafe -fstrip -lc -L"$multi" $LP $L -femit-bin="$d/e1" > "$d/err.txt" 2>&1); then
    printf 'const std = @import("std");\n%s\npub fn main() void { var x: u8 = 255; _ = &x; x += 1; std.mem.doNotOptimizeAway(x); }\n' "${V[$v]}" > "$d/ovf.zig"
    (cd "$d" && "$ZIG" build-exe ovf.zig -O ReleaseSafe -fstrip -lc -femit-bin="$d/ovf" >/dev/null 2>&1); ("$d/ovf" > "$d/ovf.out" 2>&1); ovf="exit=$? $(head -c 80 "$d/ovf.out" | tr '\n' ' ')"
    tls=$(readelf -lW "$d/e1" | awk '$1=="TLS"{print $6}'); printf '%-16s %10s %8s %-9s %s\n' "$v" "$(stat -c%s "$d/e1")" "$(xz -9e -c "$d/e1" | wc -c)" "${tls:-none}" "overflow test: $ovf"
  else printf '%-16s build failed: %s\n' "$v" "$(grep -m1 error "$d/err.txt" | cut -c1-200)"; fi
done
} > "$RES/variants.txt" 2>&1
cat "$RES/variants.txt"

# E8 proxy: the Android JNI core with and without the tuned options, built as
# a shared library for aarch64-linux-gnu (glibc, not bionic). The TLS block
# comes from the Zig standard library options, not from the libc.
E8="$(dirname "$E1")/e8/core/zig"
{
printf '%-8s %10s %8s %s\n' core bytes xz tls
for v in default tuned; do
  d="$B/e8-$v"; mkdir -p "$d"; cp "$E8/core.zig" "$B/tuned.zig" "$d/"; cp "$(dirname "$E1")/e8/web/index.html" "$d/" 2>/dev/null || true
  [ "$v" = tuned ] && printf '\n%s\n' "${V[tuned]}" >> "$d/core.zig"
  if (cd "$d" && "$ZIG" build-lib core.zig -dynamic -target aarch64-linux-gnu -O ReleaseSafe -fstrip -lc -femit-bin="$d/libcore.so" > "$d/err.txt" 2>&1); then
    tls=$(readelf -lW "$d/libcore.so" | awk '$1=="TLS"{print $6}'); printf '%-8s %10s %8s %s\n' "$v" "$(stat -c%s "$d/libcore.so")" "$(xz -9e -c "$d/libcore.so" | wc -c)" "${tls:-none}"
  else printf '%-8s build failed: %s\n' "$v" "$(grep -m1 error "$d/err.txt" | cut -c1-200)"; fi
done
} > "$RES/e8-proxy.txt" 2>&1
cat "$RES/e8-proxy.txt"
