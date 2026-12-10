#!/usr/bin/env bash
# E8: Android host skeleton (Kotlin + JNI) for candidates C (Zig) and R (Rust).
# Builds both native cores for arm64-v8a and x86_64, packages one APK per
# core, checks the JNI glue on a desktop JVM, and records sizes, build times,
# glue lines and ELF properties. Run on a disposable builder only:
#   ./run.sh probe   machine facts, nothing installed
#   ./run.sh all     install toolchains, build, measure
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e8}"
RES="${RES:-$HERE/results}"
ZIG_VERSION="${ZIG_VERSION:-0.17.1}"
ZIG_APK_MODE="${ZIG_APK_MODE:-ReleaseSafeTuned}"   # Zig build that goes into the APK
GRADLE_VERSION="${GRADLE_VERSION:-8.11.1}"
NDK_MAJOR="${NDK_MAJOR:-27}"
API=26
ABIS="arm64-v8a:aarch64-linux-android x86_64:x86_64-linux-android"
mkdir -p "$WORK" "$RES"
OUT="$RES/e8.json"

log() { echo "[e8] $(date +%H:%M:%S) $*" >&2; }
secs() { python3 -c 'import sys; print(round(float(sys.argv[2]) - float(sys.argv[1]), 2))' "$1" "$EPOCHREALTIME"; }
record() { # record <key> <json value>
  python3 - "$OUT" "$1" "$2" <<'PY'
import json, os, sys
f, k, v = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
d = json.load(open(f)) if os.path.exists(f) else {}
d[k] = v
json.dump(d, open(f, "w"), indent=2)
PY
}
clean() { sed -e "s|$WORK|<work>|g" -e "s|$HERE|<e8>|g"; }

probe() {
  {
    echo "os: $(. /etc/os-release && echo "$PRETTY_NAME")"
    echo "kernel: $(uname -r | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/')"
    echo "arch: $(uname -m)"
    echo "cpus: $(nproc)"
    echo "memory: $(free -m | awk '/Mem:/ {print $2}') MiB"
    echo "disk free: $(df -m --output=avail /var/tmp | tail -1) MiB"
    if [ -e /dev/kvm ]; then echo "kvm: present"; else echo "kvm: absent"; fi
    echo "cpu virtualization flags: $(grep -c -E 'vmx|svm' /proc/cpuinfo || true)"
  } | tee "$RES/probe.txt"
}

deps() {
  log "packages"
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    openjdk-21-jdk-headless build-essential curl ca-certificates unzip xz-utils python3 binutils >/dev/null
  JAVA_HOME="$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")"
  export JAVA_HOME
}

toolchains() {
  log "rust"
  export RUSTUP_HOME="$WORK/rustup" CARGO_HOME="$WORK/cargo"
  if [ ! -x "$CARGO_HOME/bin/cargo" ]; then
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs -o "$WORK/rustup-init.sh"
    RUSTUP_INIT_SKIP_PATH_CHECK=yes sh "$WORK/rustup-init.sh" -y -q --profile minimal --no-modify-path >/dev/null
  fi
  "$CARGO_HOME/bin/rustup" target add aarch64-linux-android x86_64-linux-android >/dev/null 2>&1
  log "zig"
  if [ ! -f "$WORK/zig.path" ]; then
    python3 - "$ZIG_VERSION" "$WORK" <<'PY'
import hashlib, json, sys, tarfile, urllib.request, platform, os
ver, work = sys.argv[1], sys.argv[2]
arch = {"x86_64": "x86_64", "aarch64": "aarch64"}[platform.machine()]
entry = json.load(urllib.request.urlopen("https://ziglang.org/download/index.json"))[ver][f"{arch}-linux"]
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
  log "gradle"
  if [ ! -d "$WORK/gradle-$GRADLE_VERSION" ]; then
    local base="https://services.gradle.org/distributions/gradle-$GRADLE_VERSION-bin.zip"
    curl -sSfL "$base" -o "$WORK/gradle.zip"
    echo "$(curl -sSfL "$base.sha256")  $WORK/gradle.zip" | sha256sum -c --quiet
    unzip -q "$WORK/gradle.zip" -d "$WORK"
  fi
  GRADLE="$WORK/gradle-$GRADLE_VERSION/bin/gradle"
  log "android sdk"
  SDK="$WORK/android-sdk"
  if [ ! -x "$SDK/cmdline-tools/latest/bin/sdkmanager" ]; then
    # Pick the command-line tools archive from Google's repository index and
    # check it against the SHA-1 listed there.
    python3 - "$WORK" <<'PY'
import hashlib, sys, urllib.request, xml.etree.ElementTree as ET
work = sys.argv[1]
base = "https://dl.google.com/android/repository/"
root = ET.fromstring(urllib.request.urlopen(base + "repository2-3.xml").read())
local = lambda e: e.tag.rsplit("}", 1)[-1]
for pkg in root.iter():
    if local(pkg) == "remotePackage" and pkg.get("path") == "cmdline-tools;latest":
        for arch in pkg.iter():
            if local(arch) != "archive":
                continue
            host = [e.text for e in arch.iter() if local(e) == "host-os"]
            if host != ["linux"]:
                continue
            url = [e.text for e in arch.iter() if local(e) == "url"][0]
            sha1 = [e.text for e in arch.iter() if local(e) == "checksum"][0]
            data = urllib.request.urlopen(base + url).read()
            if hashlib.sha1(data).hexdigest() != sha1:
                sys.exit("cmdline-tools checksum mismatch")
            open(work + "/cmdline-tools.zip", "wb").write(data)
            print(url)
            sys.exit(0)
sys.exit("cmdline-tools not found in the repository index")
PY
    rm -rf "$WORK/ct" && unzip -q "$WORK/cmdline-tools.zip" -d "$WORK/ct"
    mkdir -p "$SDK/cmdline-tools" && mv "$WORK/ct/cmdline-tools" "$SDK/cmdline-tools/latest"
  fi
  SDKM="$SDK/cmdline-tools/latest/bin/sdkmanager"
  # Licenses accepted on the disposable builder only, to download build tools.
  yes | "$SDKM" --sdk_root="$SDK" --licenses >/dev/null 2>&1 || true
  # Newest stable NDK of the chosen major version, from the same index.
  NDK_VERSION="$(python3 - "$NDK_MAJOR" <<'PY'
import sys, urllib.request, xml.etree.ElementTree as ET
major = sys.argv[1]
root = ET.fromstring(urllib.request.urlopen("https://dl.google.com/android/repository/repository2-3.xml").read())
local = lambda e: e.tag.rsplit("}", 1)[-1]
found = []
for pkg in root.iter():
    path = pkg.get("path") or ""
    if local(pkg) == "remotePackage" and path.startswith(f"ndk;{major}."):
        ch = [e.get("ref") for e in pkg.iter() if local(e) == "channelRef"]
        if ch == ["channel-0"]:
            found.append(tuple(int(x) for x in path[4:].split(".")))
if not found:
    sys.exit("no stable NDK found")
print(".".join(map(str, max(found))))
PY
)"
  local t0=$EPOCHREALTIME
  "$SDKM" --sdk_root="$SDK" --install "platforms;android-35" "build-tools;35.0.0" "platform-tools" "ndk;$NDK_VERSION" >/dev/null
  record sdk_install_s "$(secs "$t0")"
  NDK="$SDK/ndk/$NDK_VERSION"
  TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
  record versions "$(python3 - "$("$CARGO_HOME/bin/rustc" -V)" "$("$ZIG" version)" "$GRADLE_VERSION" "$NDK_VERSION" "$(java -version 2>&1 | head -1)" "$("$TC/bin/clang" --version | head -1)" <<'PY'
import json, sys
print(json.dumps(dict(zip(["rustc", "zig", "gradle", "ndk", "java", "ndk_clang"], sys.argv[1:]))))
PY
)"
  record toolchain_mib "$(python3 - "$SDK" "$NDK" "$RUSTUP_HOME" <<'PY'
import json, os, sys
def mib(p):
    t = 0
    for d, _, fs in os.walk(p):
        for f in fs:
            fp = os.path.join(d, f)
            if not os.path.islink(fp):
                t += os.path.getsize(fp)
    return round(t / 2**20, 1)
sdk, ndk, rustup = sys.argv[1:]
r = {"ndk": mib(ndk)}
for name in ("platforms", "build-tools", "platform-tools", "cmdline-tools"):
    r[name] = mib(os.path.join(sdk, name))
for tc in os.listdir(os.path.join(rustup, "toolchains")):
    for t in ("aarch64-linux-android", "x86_64-linux-android"):
        p = os.path.join(rustup, "toolchains", tc, "lib", "rustlib", t)
        if os.path.isdir(p):
            r["rust_std_" + t] = mib(p)
print(json.dumps(r))
PY
)"
}

jni_check() {
  log "jni table check"
  "$TC/bin/clang" --target=aarch64-linux-android$API -fsyntax-only "$HERE/jni_check.c"
  gcc -fsyntax-only -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" "$HERE/jni_check.c"
  record jni_index_check '"passed (NDK and JDK headers)"'
}

build_zig() {
  local Z="$WORK/zig-src"
  rm -rf "$Z" && mkdir -p "$Z" && cp "$HERE/core/zig/core.zig" "$HERE/web/index.html" "$Z/"
  # ReleaseSafeTuned: ReleaseSafe plus the small panic handler and no
  # per-thread signal stack (../e1/zig/src/tuned.zig, see E1 round 2).
  local ZT="$WORK/zig-src-tuned"
  rm -rf "$ZT" && cp -r "$Z" "$ZT" && cp "$HERE/../e1/zig/src/tuned.zig" "$ZT/"
  printf '\npub const panic = @import("tuned.zig").panic;\npub const std_options = @import("tuned.zig").std_options;\n' >> "$ZT/core.zig"
  local mode abi tr out t0 method times="{}" src opt
  for mode in ReleaseSafe ReleaseSmall ReleaseSafeTuned; do
    src="$Z"; opt="$mode"
    if [ "$mode" = ReleaseSafeTuned ]; then src="$ZT"; opt=ReleaseSafe; fi
    for pair in $ABIS; do
      abi="${pair%%:*}"; tr="${pair#*:}"; out="$WORK/libs/zig-$mode/$abi"
      mkdir -p "$out"
      # libc paths file: the format of the native `zig libc` output, with
      # the NDK sysroot for headers and crt objects.
      "$ZIG" libc | python3 -c '
import sys
inc, sysinc, crt = sys.argv[1:]
for line in sys.stdin:
    line = line.rstrip("\n")
    if "=" not in line or line.startswith("#"):
        print(line); continue
    k, v = line.split("=", 1)
    v = {"include_dir": inc, "sys_include_dir": sysinc, "crt_dir": crt}.get(k, crt if v else "")
    if k in ("cc_dir", "gcc_dir"):
        v = crt
    print(f"{k}={v}")
' "$TC/sysroot/usr/include" "$TC/sysroot/usr/include/$tr" "$TC/sysroot/usr/lib/$tr/$API" > "$WORK/libc-$tr.txt"
      clean < "$WORK/libc-$tr.txt" > "$RES/zig-libc-$tr.txt"
      log "zig $mode $abi"
      export ZIG_GLOBAL_CACHE_DIR="$WORK/zc-$mode-$abi" ZIG_LOCAL_CACHE_DIR="$WORK/zl-$mode-$abi"
      rm -rf "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"
      t0=$EPOCHREALTIME
      # 16 KiB ELF alignment for devices with 16 KiB pages.
      if (cd "$src" && "$ZIG" build-lib core.zig -dynamic -target "$tr" -O "$opt" -fstrip -lc \
            --libc "$WORK/libc-$tr.txt" -z max-page-size=16384 -z common-page-size=16384 -fsoname=libtureen_core.so \
            -femit-bin="$out/libtureen_core.so") 2>"$WORK/zig-direct.err"; then
        method="zig build-lib"
      else
        clean < "$WORK/zig-direct.err" > "$RES/zig-direct-$mode-$abi.log"
        # Fallback: Zig object without libc paths (malloc and free stay
        # undefined), linked by the NDK's clang like the Rust build.
        (cd "$src" && "$ZIG" build-obj core.zig -target "$tr" -O "$opt" -fstrip -fPIC -fno-stack-check \
            -femit-bin="$WORK/core-$mode-$abi.o")
        "$TC/bin/$tr$API-clang" -shared -Wl,-soname,libtureen_core.so -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 -o "$out/libtureen_core.so" "$WORK/core-$mode-$abi.o"
        method="zig build-obj + NDK clang"
      fi
      times="$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]); d[sys.argv[2]]={"s": float(sys.argv[3]), "method": sys.argv[4]}; print(json.dumps(d))' \
        "$times" "$mode/$abi" "$(secs "$t0")" "$method")"
    done
  done
  record zig_build "$times"
  # Desktop build for the JVM check.
  mkdir -p "$WORK/libs/host"
  for mode in ReleaseSafe ReleaseSmall; do
    (cd "$Z" && "$ZIG" build-lib core.zig -dynamic -O "$mode" -fstrip -lc -femit-bin="$WORK/libs/host/libzig-$mode.so")
  done
  (cd "$ZT" && "$ZIG" build-lib core.zig -dynamic -O ReleaseSafe -fstrip -lc -femit-bin="$WORK/libs/host/libzig-ReleaseSafeTuned.so")
}

build_rust() {
  local R="$WORK/rust-src" t0 times="{}" pair abi tr
  rm -rf "$R" && cp -r "$HERE/core/rust" "$R" && cp "$HERE/web/index.html" "$R/src/"
  export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$TC/bin/aarch64-linux-android$API-clang"
  export CARGO_TARGET_X86_64_LINUX_ANDROID_LINKER="$TC/bin/x86_64-linux-android$API-clang"
  # 16 KiB ELF alignment (Android page-size guide); NDK r27 uses 4 KiB by default.
  export CARGO_TARGET_AARCH64_LINUX_ANDROID_RUSTFLAGS="-C link-arg=-Wl,-z,max-page-size=16384 -C link-arg=-Wl,-z,common-page-size=16384"
  export CARGO_TARGET_X86_64_LINUX_ANDROID_RUSTFLAGS="-C link-arg=-Wl,-z,max-page-size=16384 -C link-arg=-Wl,-z,common-page-size=16384"
  log "rust fetch"
  t0=$EPOCHREALTIME
  (cd "$R" && "$CARGO_HOME/bin/cargo" fetch -q)
  record rust_fetch_s "$(secs "$t0")"
  cp "$R/Cargo.lock" "$RES/Cargo.lock"
  for pair in $ABIS; do
    abi="${pair%%:*}"; tr="${pair#*:}"
    log "rust $abi"
    t0=$EPOCHREALTIME
    (cd "$R" && "$CARGO_HOME/bin/cargo" build -q --offline --release --target-dir "$R/target" --target "$tr")
    times="$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]); d[sys.argv[2]]=float(sys.argv[3]); print(json.dumps(d))' "$times" "$abi" "$(secs "$t0")")"
    mkdir -p "$WORK/libs/rust/$abi"
    cp "$R/target/$tr/release/libtureen_core.so" "$WORK/libs/rust/$abi/"
  done
  record rust_build_s "$times"
  (cd "$R" && "$CARGO_HOME/bin/cargo" build -q --offline --release --target-dir "$R/target")
  cp "$R/target/release/libtureen_core.so" "$WORK/libs/host/librust.so"
}

jvm_check() {
  log "jvm check"
  rm -rf "$WORK/jvm" && mkdir -p "$WORK/jvm"
  javac -d "$WORK/jvm" "$HERE"/jvm/tureen/e8/*.java
  local v
  for v in zig-ReleaseSafe zig-ReleaseSmall zig-ReleaseSafeTuned rust; do
    java -cp "$WORK/jvm" tureen.e8.Test "$WORK/libs/host/lib$v.so" "$HERE/web/index.html" > "$RES/jvm-$v.json"
  done
}

elf_report() {
  log "elf report"
  local f
  {
    for f in "$WORK"/libs/*/*/libtureen_core.so "$WORK"/libs/host/*.so; do
      echo "== ${f#"$WORK"/libs/}"
      readelf -lW "$f" | awk '$1 == "LOAD" || $1 == "TLS" || $1 == "GNU_RELRO" {print "  " $1, "vaddr=" $3, "memsz=" $6, "align=" $NF}'
      readelf -dW "$f" | awk '/NEEDED|SONAME/ {print "  " $2, $NF}'
      echo "  exported: $(nm -D --defined-only "$f" | awk '{print $3}' | grep -c . ) ($(nm -D --defined-only "$f" | awk '{print $3}' | grep -E '^(Java_|JNI_)' | tr '\n' ' '))"
      echo "  emutls symbols: $(nm -D "$f" | grep -c emutls || true)"
    done
  } | clean | tee "$RES/elf.txt"
  local bad=0
  for f in "$WORK"/libs/{zig-*,rust}/*/libtureen_core.so; do
    for a in $(readelf -lW "$f" | awk '$1 == "LOAD" {print $NF}'); do
      if (( a < 16384 )); then echo "LOAD alignment $a: ${f#"$WORK"/libs/}"; bad=1; fi
    done
  done
  # GNU_RELRO must end on a 16 KiB boundary or at the end of its LOAD segment.
  for f in "$WORK"/libs/{zig-*,rust}/*/libtureen_core.so; do
    readelf -lW "$f" | python3 -c '
import sys
loads, relro = [], None
for line in sys.stdin:
    p = line.split()
    if p and p[0] in ("LOAD", "GNU_RELRO"):
        va, mem = int(p[2], 16), int(p[5], 16)
        if p[0] == "LOAD": loads.append((va, va + mem))
        else: relro = (va, va + mem)
if relro is None: sys.exit(0)
end = relro[1]
ok = end % 0x4000 == 0 or any(a <= relro[0] < b and b == end for a, b in loads)
sys.exit(0 if ok else 1)
' || { echo "GNU_RELRO end not 16 KiB safe: ${f#"$WORK"/libs/}"; bad=1; }
  done
  if [ "$bad" = 0 ]; then record android_16k_check '"passed: LOAD alignment and GNU_RELRO end"'; else record android_16k_check '"FAILED"'; fi
}

build_apks() {
  local A="$WORK/android" pair abi flavor t0
  rm -rf "$A" && cp -r "$HERE/android" "$A"
  for pair in $ABIS; do
    abi="${pair%%:*}"
    mkdir -p "$A/app/src/zig/jniLibs/$abi" "$A/app/src/rust/jniLibs/$abi"
    cp "$WORK/libs/zig-$ZIG_APK_MODE/$abi/libtureen_core.so" "$A/app/src/zig/jniLibs/$abi/"
    cp "$WORK/libs/rust/$abi/libtureen_core.so" "$A/app/src/rust/jniLibs/$abi/"
  done
  record zig_apk_mode "\"$ZIG_APK_MODE\""
  echo "sdk.dir=$SDK" > "$A/local.properties"
  export GRADLE_USER_HOME="$WORK/gradle-home" ANDROID_HOME="$SDK"
  for flavor in Zig Rust; do
    log "gradle $flavor"
    t0=$EPOCHREALTIME
    "$GRADLE" -p "$A" --no-daemon -q --console=plain -Pe8.ndk="$NDK_VERSION" ":app:assemble${flavor}Release" 2>&1 | clean | tail -40
    record "gradle_${flavor,,}_release_s" "$(secs "$t0")"
  done
  local BT="$SDK/build-tools/35.0.0"
  for flavor in zig rust; do
    local apk="$A/app/build/outputs/apk/$flavor/release/app-$flavor-release.apk"
    "$BT/apksigner" verify "$apk"
    if "$BT/zipalign" -c -P 16 4 "$apk" >/dev/null 2>&1; then echo "$flavor: zipalign 16 KiB check passed"; else echo "$flavor: zipalign 16 KiB check FAILED"; fi
    python3 - "$apk" "$RES/apk-$flavor.json" <<'PY'
import json, sys, zipfile, os
apk, out = sys.argv[1:]
z = zipfile.ZipFile(apk)
groups = {}
for i in z.infolist():
    g = ("lib/" + i.filename.split("/")[1]) if i.filename.startswith("lib/") else (
        "dex" if i.filename.endswith(".dex") else ("META-INF" if i.filename.startswith("META-INF/") else "other"))
    s = groups.setdefault(g, {"files": 0, "stored_bytes": 0, "uncompressed_bytes": 0})
    s["files"] += 1; s["stored_bytes"] += i.compress_size; s["uncompressed_bytes"] += i.file_size
libs = {i.filename: {"stored": i.compress_size, "size": i.file_size, "compressed": i.compress_type != 0}
        for i in z.infolist() if i.filename.startswith("lib/")}
json.dump({"apk_bytes": os.path.getsize(apk), "groups": groups, "libs": libs}, open(out, "w"), indent=2)
PY
  done | tee "$RES/apk-checks.txt"
  record gradle_home_mib "$(du -sm "$GRADLE_USER_HOME" | cut -f1)"
}

sizes() {
  python3 - "$WORK/libs" "$OUT" <<'PY'
import json, lzma, os, sys
libs, out = sys.argv[1:]
d = json.load(open(out))
r = {}
for v in sorted(os.listdir(libs)):
    for abi in sorted(os.listdir(os.path.join(libs, v))):
        p = os.path.join(libs, v, abi)
        if os.path.isdir(p):
            p = os.path.join(p, "libtureen_core.so")
            key = f"{v}/{abi}"
        else:
            key = f"{v}/{abi}"
        data = open(p, "rb").read()
        r[key] = {"raw": len(data), "xz": len(lzma.compress(data, preset=9 | lzma.PRESET_EXTREME))}
d["lib_sizes"] = r
json.dump(d, open(out, "w"), indent=2)
PY
}

glue_lines() {
  python3 - "$HERE" "$OUT" <<'PY'
import json, os, sys
here, out = sys.argv[1:]
def count(path):
    n = 0
    block = False
    for line in open(os.path.join(here, path)):
        s = line.strip()
        if not s:
            continue
        if block:
            block = "*/" not in s
            continue
        if s.startswith("/*"):
            block = "*/" not in s
            continue
        if s.startswith(("//", "#", "<!--", "*")):
            continue
        n += 1
    return n
files = {
    "kotlin_host": ["android/app/src/main/java/tureen/e8/MainActivity.kt", "android/app/src/main/java/tureen/e8/Native.kt"],
    "android_build_config": ["android/settings.gradle.kts", "android/build.gradle.kts", "android/gradle.properties",
                             "android/app/build.gradle.kts", "android/app/proguard-rules.pro",
                             "android/app/src/main/AndroidManifest.xml"],
    "zig_core_with_jni": ["core/zig/core.zig"],
    "rust_core_with_jni": ["core/rust/src/lib.rs", "core/rust/Cargo.toml"],
}
d = json.load(open(out))
d["code_lines"] = {k: {f: count(f) for f in v} for k, v in files.items()}
json.dump(d, open(out, "w"), indent=2)
PY
}

case "${1:-all}" in
  probe) probe ;;
  all)
    rm -f "$OUT"
    probe; deps; toolchains; jni_check
    build_zig; build_rust; jvm_check; elf_report; sizes; build_apks; glue_lines
    log "done"
    ;;
  *) echo "usage: $0 probe|all" >&2; exit 2 ;;
esac
