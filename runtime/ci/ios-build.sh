#!/usr/bin/env bash
# Local step for a trusted macOS worker. No project, xcodebuild or network.
set -euo pipefail
umask 077
die() { echo "ios-build: $*" >&2; exit 2; }
runtime="$(cd "$(dirname "$0")/.." && pwd)"
ios="$runtime/src/pal/ios"
sdk=${1:-iphonesimulator}
variant=${2:-release}
case "$sdk" in
  iphonesimulator) arch=${SIM_ARCH:-$(uname -m)}; suffix=-simulator; platform=iPhoneSimulator ;;
  iphoneos) arch=arm64; suffix=; platform=iPhoneOS ;;
  *) die "expected iphonesimulator or iphoneos" ;;
esac
case "$arch" in arm64|x86_64) ;; *) die "invalid simulator architecture" ;; esac
case "$variant" in
  release) dev=0 ;;
  dev) dev=1 ;;
  *) die "expected release or dev" ;;
esac
id=${BUNDLE_ID:-dev.tureen.ios.$variant}
[[ "$id" =~ ^[a-zA-Z0-9-]+(\.[a-zA-Z0-9-]+)+$ ]] || die "invalid bundle identifier"
[[ -f "${APP_MANIFEST:?set APP_MANIFEST to the app manifest}" ]] || die "missing manifest"
[[ -d "${WEB_DIR:?set WEB_DIR to the built frontend only}" && ! -L "$WEB_DIR" ]] || die "invalid web directory"
bad=$(find "$WEB_DIR" -mindepth 1 \( -name '.*' -o ! \( -type d -o -type f \) \) -print)
[[ -z "$bad" ]] || die "frontend contains a hidden file, link or special file"
if (( dev )); then
  port=${DEV_PORT:-5173}
  [[ "$port" =~ ^[1-9][0-9]{0,4}$ ]] && (( port < 65536 && port != 80 )) || die "invalid non-default loopback port"
fi
identity=${SIGN_IDENTITY:--}
if [[ "$identity" != - ]]; then
  [[ "$sdk" == iphoneos && -f "${PROVISIONING_PROFILE:?}" && -f "${SIGN_ENTITLEMENTS:?}" ]] ||
    die "development signing needs iphoneos, a matching profile and entitlements"
fi
[[ $(uname -s) == Darwin ]] || die "requires macOS with Apple iOS SDKs"
sysroot=$(xcrun --sdk "$sdk" --show-sdk-path)
out=${OUT_DIR:?set OUT_DIR to a new build directory outside the frontend}
# Refuse to merge with an old signed bundle or copy the output into itself.
web=$(cd "$WEB_DIR" && pwd -P)
parent=$(cd "$(dirname "$out")" && pwd -P)
[[ "$parent/" != "$web/"* ]] || die "output inside frontend"
mkdir "$out"
app="$out/Tureen.app"
# Keep the job private, but let the installed bundle be read by its app user.
umask 022
mkdir "$app"
cp -RX "$web" "$app/web"
cp -X "$APP_MANIFEST" "$app/tureen.json"
info="$app/Info.plist"
cp "$ios/Info.plist" "$info"
pb=$(PATH="$PATH:/usr/libexec" command -v PlistBuddy) || die "missing PlistBuddy"
"$pb" -c "Set :CFBundleIdentifier $id" "$info"
"$pb" -c 'Add :CFBundleSupportedPlatforms array' -c "Add :CFBundleSupportedPlatforms:0 string $platform" "$info"
if (( dev )); then
  "$pb" -c "Add :TureenDevOrigin string http://localhost:$port" \
    -c 'Add :NSAppTransportSecurity dict' -c 'Add :NSAppTransportSecurity:NSAllowsLocalNetworking bool true' \
    -c 'Add :NSLocalNetworkUsageDescription string Connect to the development server.' \
    -c 'Add :NSBonjourServices array' -c 'Add :NSBonjourServices:0 string _tureen._tcp' "$info"
fi
plutil -lint "$info"

# Match the C linkage used by runtime/cmake/embed.cmake without a host build.
{
  echo '#include <stddef.h>'
  echo 'extern "C" const unsigned char tureen_bridge_js[] = {'
  od -An -v -tu1 "$runtime/src/js/bridge.js" | awk '{for (i=1;i<=NF;i++) printf "%s,", $i; print ""}'
  echo '}; extern "C" const size_t tureen_bridge_js_len = sizeof(tureen_bridge_js);'
} > "$out/bridge.cpp"
src="$runtime/src"
xcrun --sdk "$sdk" clang++ -target "$arch-apple-ios15.0$suffix" -isysroot "$sysroot" \
  -std=c++17 -fobjc-arc -O2 -fstack-protector-strong -DTUREEN_IOS_DEV="$dev" \
  -I"$runtime/include" -I"$runtime/apps/common" -I"$src/core" -I"$src/modules" \
  "$ios/main.mm" "$ios/pal_ios.mm" "$src/pal/pal_modules_unsupported.cpp" "$src/pal/pal_surface_unsupported.cpp" "$out/bridge.cpp" \
  "$src"/core/{json,manifest,policy,ops,app_dirs,runtime,surface,util}.cpp "$src/generated/ops.cpp" \
  "$src/modules/core_modules.cpp" -framework Foundation -framework UIKit -framework WebKit \
  -Wl,-dead_strip -o "$app/Tureen"
chmod -R a+rX "$app"
if [[ "$identity" == - ]]; then
  codesign --force --sign - "$app"
else
  cp -X "$PROVISIONING_PROFILE" "$app/embedded.mobileprovision"
  codesign --force --sign "$identity" --entitlements "$SIGN_ENTITLEMENTS" --generate-entitlement-der "$app"
fi
codesign --verify --strict "$app"
printf '%s\n' "$app"
