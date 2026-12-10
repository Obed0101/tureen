#!/usr/bin/env bash
# E4 follow-up to the E1 memory finding: do the E4 Zig binaries carry the
# 256 KiB thread-local block that E1's Zig ReleaseSafe build had? Builds the
# Zig `minimal` and `standard` profiles (as run.sh does), the `minimal` core
# as a ReleaseSafe kit object, and prints their TLS program headers and
# sections. Disposable builder only.
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e4tls}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
mkdir -p "$WORK" "$RES"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  libwebkit2gtk-4.1-dev build-essential pkg-config curl ca-certificates xz-utils python3 >/dev/null
python3 - "$ZIG_VERSION" "$WORK" <<'PY'
import hashlib, json, sys, tarfile, urllib.request, platform, os
ver, work = sys.argv[1], sys.argv[2]
arch = {"x86_64": "x86_64", "aarch64": "aarch64"}[platform.machine()]
entry = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))[ver][f"{arch}-linux"]
data = urllib.request.urlopen(entry["tarball"]).read()
if hashlib.sha256(data).hexdigest() != entry["shasum"]:
    sys.exit("zig tarball checksum mismatch")
path = os.path.join(work, "zig.tar.xz"); open(path, "wb").write(data)
with tarfile.open(path) as t:
    t.extractall(os.path.join(work, "zig"), filter="data")
PY
ZIG="$(find "$WORK/zig" -maxdepth 2 -name zig -type f | head -1)"
export ZIG_GLOBAL_CACHE_DIR="$WORK/zig-global" ZIG_LOCAL_CACHE_DIR="$WORK/zig-local"
Z="$WORK/src"; rm -rf "$Z"; cp -r "$HERE/zig" "$Z"; cp "$HERE/web/index.html" "$Z/index.html"
libs="webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1"
L=(-lc -L"/usr/lib/$(gcc -dumpmachine)" $(pkg-config --libs-only-L $libs) $(pkg-config --libs-only-l $libs))
printf 'pub const main = @import("core.zig").main;\ncomptime {}\n' > "$Z/profile_minimal.zig"
printf 'pub const main = @import("core.zig").main;\ncomptime { _ = @import("mod_fs.zig"); _ = @import("mod_clipboard.zig"); _ = @import("mod_dialog.zig"); _ = @import("mod_shell.zig"); _ = @import("mod_notification.zig"); _ = @import("mod_menu.zig"); }\n' > "$Z/profile_standard.zig"
{
  for p in minimal standard; do
    for mode in ReleaseSafe ReleaseSmall; do
      (cd "$Z" && "$ZIG" build-exe "profile_$p.zig" -O $mode -fstrip "${L[@]}" -femit-bin="$WORK/app-$p-$mode")
      echo "== zig profile $p $mode"
      readelf -lW "$WORK/app-$p-$mode" | grep -E '^ *TLS' || echo "  no TLS segment"
    done
  done
} | tee "$RES/tls-check.txt"
