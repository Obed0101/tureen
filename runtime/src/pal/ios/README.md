# iOS host: macOS verification

**UNVERIFIED on iOS.** This single-scene, minimal-profile host needs the Apple
iOS SDKs, not an Xcode project or the Xcode GUI. The release variant reads
the signed bundle's manifest and frontend via `tureen://app/`. It does not
enable an HTTP origin. Desktop-only calls return `E_UNSUPPORTED`.

The dev variant opens one explicit loopback port. Live reload comes from the
frontend server's HMR client, not native polling. The simulator can use the
Mac's loopback; a phone needs its own authorized loopback tunnel. Pairing,
discovery, tunnel setup and App Store distribution are not implemented here.
For a Linux-initiated build and install, see the
[worker and device guide](../../../../docs/guides/build-workers.md#linux-initiated-physical-device-check-unverified).
The Mac signs the bundle and runs `devicectl`; Linux verifies the returned
IPA and serves the fixture through a separate phone-to-Linux loopback tunnel.
This physical-device path is **UNVERIFIED**.

## Simulator

On a Mac with iOS SDK 16.4 or newer, a booted simulator (iOS 15+) and Vite
already available on PATH, run from the repository root:

```sh
work=$(mktemp -d)
export APP_MANIFEST="$PWD/runtime/tests/ios/tureen.json"
cp -R runtime/tests/ios/web "$work/web"
export WEB_DIR="$work/web"
for variant in release dev; do
  OUT_DIR="$work/$variant" runtime/ci/ios-build.sh iphonesimulator "$variant"
  codesign --verify --strict "$work/$variant/Tureen.app"
  xcrun simctl install booted "$work/$variant/Tureen.app"
done
xcrun simctl launch booted dev.tureen.ios.release
```

Expect **PASS** at `tureen://app/index.html`: the page fetched a packaged
asset and received the desktop-only error through the core's reply channel.
Then, in the same shell:

```sh
cp -R "$WEB_DIR" "$work/live"
vite "$work/live" --host localhost --port 5173 --strictPort &
vite_pid=$!
curl --fail --silent --retry 10 --retry-connrefused http://localhost:5173/index.html >/dev/null
xcrun simctl launch booted dev.tureen.ios.dev
```

Expect **PASS** at `http://localhost:5173/index.html`. Edit the heading in
`$work/live/index.html`; verify it changes without reinstall and PASS returns.
Background and resume the app; check that it still responds. Stop the test
server with `kill "$vite_pid"`. Set `DEV_PORT` at build time to change the
port. Set `SIM_ARCH` to choose arm64 or x86_64; simulator and device
binaries are separate bundles, not a fat binary.

## Device

The default ad-hoc signature checks bundle construction only. Do not use
it to test device installation. For a development installation, authorize
signing on the Mac and export `BUNDLE_ID`, `SIGN_IDENTITY` (an installed
identity), `PROVISIONING_PROFILE`, and `SIGN_ENTITLEMENTS` (local files).
The profile must cover the device and bundle ID, and the entitlements must
match the profile. Do not put signing inputs in the repository or frontend.
With the same fixture variables and a consenting developer-mode device:

```sh
OUT_DIR="$work/device" runtime/ci/ios-build.sh iphoneos release
codesign --verify --strict "$work/device/Tureen.app"
xcrun devicectl device install app --device "$DEVICE_ID" "$work/device/Tureen.app"
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID"
```

Check the same packaged PASS result. For device HMR, first supply the
authorized tunnel to the Vite server; repeat with `iphoneos dev` and a
fresh output directory. A successful signature check alone is not evidence
of installation, WebKit IPC, live reload or remote worker integration.
