#!/usr/bin/env bash
# Build only on a disposable Linux worker. APP_PACK may name a CLI-produced .tpak.
set -euo pipefail
src=$(cd "$(dirname "$0")/.." && pwd)
cache=${ANDROID_CACHE:-"$HOME/.cache/tureen-android"}
out=${RES:-"$PWD/runtime/results/android"}
mkdir -p "$cache" "$out"
work=$(mktemp -d)
sudo apt-get -o Acquire::Retries=3 update -qq
sudo apt-get -o DPkg::Lock::Timeout=300 install -y -qq --no-install-recommends default-jdk-headless curl unzip zip ninja-build cmake g++ b3sum nodejs \
  pkg-config libssl-dev libsecret-1-dev dbus gnome-keyring openssl >/dev/null
JAVA_HOME=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")
export JAVA_HOME
export ANDROID_HOME="$cache/sdk" ANDROID_USER_HOME="$work/android-home"
node "$src/tests/android_bridge.cjs"
g++ -std=c++17 -fPIC -shared -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
  -I"$src/src/core" -I"$src/src/pairing" "$src/src/pal/android/preview.cpp" \
  "$src/src/pairing/offer.cpp" "$src/src/core/json.cpp" "$src/src/core/pack.cpp" -o "$work/libtureen_preview.so"
javac -d "$work" "$src/android/src/dev/java/dev/tureen/host/Wire.java" \
  "$src/fuzz/AndroidWireFuzz.java" "$src/tests/android/WireTest.java"
java -Djava.library.path="$work" -cp "$work" dev.tureen.host.WireTest | tee "$out/pair-wire.txt"
g++ -std=c++17 -I"$src/src/pairing" -I"$src/src/core" "$src/tests/android/linux_peer.cpp" \
  "$src/src/pairing/"{channel,offer,protocol}.cpp "$src/src/core/"{json,pack}.cpp \
  $(pkg-config --cflags --libs libsecret-1 openssl) -o "$work/linux-peer"
bash "$src/tests/android/pair-trust.sh" "$work" | tee "$out/pair-trust.txt"
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_CLI=OFF -DTUREEN_APPS=OFF -DTUREEN_FETCH_DEPS=OFF -DTUREEN_PAL=none)
cmake -S "$src" -B "$work/test" "${common[@]}"
cmake --build "$work/test" --parallel 2 --target test_android_resource test_runtime test_pack test_policy
ctest --test-dir "$work/test" -R '^(android_resource|runtime|pack|policy)$' --output-on-failure | tee "$out/tests.txt"
if ls -l /dev/kvm; then echo present; else echo absent; fi > "$out/kvm.txt"
# SDK checksums come from Google's repository2-1.xml. Extract to staging;
# an interrupted download or unzip must never count as a cache hit.
install_archive() {
  local url=$1 hash=$2 dest=$3 tmp check=sha1sum
  [[ -f "$dest/.tureen-$hash" ]] && return
  tmp=$(mktemp -d "$cache/archive.XXXXXX")
  [[ ${#hash} == 64 ]] && check=sha256sum
  curl -fLsS --retry 3 "$url" -o "$tmp/pkg.zip"
  echo "$hash  $tmp/pkg.zip" | "$check" -c -
  unzip -qo "$tmp/pkg.zip" -d "$tmp/files"
  local dirs=("$tmp"/files/*/)
  [[ ${#dirs[@]} == 1 ]]
  mkdir -p "$(dirname "$dest")"
  mv "${dirs[0]}" "$dest"
  touch "$dest/.tureen-$hash"
}
base=https://dl.google.com/android/repository
install_archive "$base/commandlinetools-linux-12266719_latest.zip" 47e61d3bb57b5e907a74f225a767a767a8b4d7a5 "$ANDROID_HOME/cmdline-tools/16.0"
install_archive "$base/platform-35_r02.zip" 0bb560a90a7a2cbd0dd8348224d518b638fe7949 "$ANDROID_HOME/platforms/android-35"
install_archive "$base/build-tools_r35_linux.zip" 2cfaa0bbb2336e9ec18ed3ecea84fa2e2af607bc "$ANDROID_HOME/build-tools/35.0.0"
install_archive "$base/platform-tools_r37.0.4-linux.zip" ea47cb02c83c6194957d618fe62c3d68bccd7f38 "$ANDROID_HOME/platform-tools"
ndk="$ANDROID_HOME/ndk/27.2.12479018"
install_archive "$base/android-ndk-r27c-linux.zip" 090e8083a715fdb1a3e402d0763c388abb03fb4e "$ndk"
install_archive https://services.gradle.org/distributions/gradle-8.11.1-bin.zip f397b287023acdba1e9f6fc5ea72d22dd63669d59ed4a289a29b1a76eee151c6 "$cache/gradle"
app="$work/project"
cp -r "$src/android" "$app"
for abi in arm64-v8a x86_64; do
  cmake -S "$src" -B "$work/$abi" "${common[@]}" -DTUREEN_TESTS=OFF \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI="$abi" \
    -DANDROID_PLATFORM=android-26 -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DANDROID_STL=c++_static
  cmake --build "$work/$abi" --parallel 2 --target tureen_android tureen_preview
  python3 "$src/ci/check_hardening.py" compile "$work/$abi" | tee "$out/hardening-compile-$abi.txt"
  mkdir -p "$app/src/main/jniLibs/$abi" "$app/src/dev/jniLibs/$abi"
  cp "$work/$abi/libtureen_android.so" "$app/src/main/jniLibs/$abi/"
  cp "$work/$abi/libtureen_preview.so" "$app/src/dev/jniLibs/$abi/"
done
mkdir -p "$app/src/main/assets"
pack="$app/src/main/assets/app.tpak"
cp "$src/NOTICES.txt" "$app/src/main/assets/NOTICE-runtime.txt"
cp "$src/../LICENSE-APACHE" "$app/src/main/assets/LICENSE-APACHE.txt"
if [[ -n "${APP_PACK:-}" ]]; then
  cp "$APP_PACK" "$pack"
else
  # The smoke fixture displays success only after a native reply.
  python3 "$src/tests/android_fixture.py" "$pack"
fi
export GRADLE_USER_HOME="$cache/gradle-home"
"$cache/gradle/bin/gradle" -p "$app" --no-daemon --max-workers=2 assemblePackedDebug assembleDevDebug
for variant in packed dev; do
  apk=("$app/build/outputs/apk/$variant/debug/"*.apk)
  "$ANDROID_HOME/build-tools/35.0.0/apksigner" verify "${apk[0]}"
  manifest=$("$ANDROID_HOME/build-tools/35.0.0/aapt" dump xmltree "${apk[0]}" AndroidManifest.xml)
  for abi in arm64-v8a x86_64; do unzip -Z1 "${apk[0]}" "lib/$abi/libtureen_android.so"; done
  if [[ $variant == dev ]]; then
    [[ "$manifest" == *'"dev.tureen.host.dev"'* && "$manifest" == *PairActivity* && "$manifest" == *android.permission.INTERNET* ]]
    for abi in arm64-v8a x86_64; do unzip -Z1 "${apk[0]}" "lib/$abi/libtureen_preview.so"; done
  elif unzip -Z1 "${apk[0]}" 'lib/*/libtureen_preview.so' >/dev/null 2>&1; then
    echo "Packed APK contains dev-only preview library" >&2; exit 1
  else
    [[ "$manifest" != *PairActivity* && "$manifest" != *android.permission.INTERNET* ]]
  fi
  cp "${apk[0]}" "$out/$variant.apk"
done
marker=${ANDROID_SMOKE_TEXT:-}
[[ -n "${APP_PACK:-}" ]] || marker="Native policy active"
boot=0
"$src/ci/android-boot.sh" "$out/packed.apk" "$out/dev.apk" "$marker" >"$out/boot.txt" || boot=$?
cat "$out/boot.txt"
[[ $boot == 0 || $boot == 77 ]] || exit "$boot"
