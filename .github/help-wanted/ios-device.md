---
title: "Help wanted: signed iOS build on a Mac and install on an iPhone"
labels: "help wanted, needs-hardware, platform/ios, platform/macos"
---

The iOS host, the macOS build worker adapter and the Linux-initiated device
check pass contract tests on Linux against Apple tool stand-ins. Nothing
has been compiled with the iOS SDK, signed or installed: the
[device status](../../runtime/results/ios/linux-macos-device.json) is
**UNVERIFIED**. This task has three levels; each one is useful on its own.

## What you need

- Level 1: a Mac with Xcode (iOS SDK 16.4 or newer), a booted iOS 15+
  simulator and Vite on `PATH` (`npm install -g vite`).
- Level 2: also an iPhone in Developer Mode and an Apple development
  identity with a provisioning profile that covers the phone and a bundle
  ID you control. Never share the identity, profile or entitlements.
- Level 3: also a Linux machine that reaches the Mac over SSH. Follow the
  [worker guide](../../docs/guides/build-workers.md#linux-initiated-physical-device-check-unverified).

## Level 1: simulator

From the repository root on the Mac
([source](../../runtime/src/pal/ios/README.md#simulator)):

```sh
git clone https://github.com/Obed0101/tureen.git && cd tureen
work=$(mktemp -d)
export APP_MANIFEST="$PWD/runtime/tests/ios/tureen.json"
cp -R runtime/tests/ios/web "$work/web"
export WEB_DIR="$work/web"
for variant in release dev; do
  OUT_DIR="$work/$variant" runtime/ci/ios-build.sh iphonesimulator "$variant" 2>&1 | tee "build-$variant.txt"
  codesign --verify --strict "$work/$variant/Tureen.app"
  xcrun simctl install booted "$work/$variant/Tureen.app"
done
xcrun simctl launch booted dev.tureen.ios.release
```

Expect **PASS** on the page at `tureen://app/index.html`. Then follow the
dev variant steps in the [source](../../runtime/src/pal/ios/README.md#simulator):
start Vite on port 5173, launch `dev.tureen.ios.dev`, edit the heading and
check that it changes without a reinstall.

## Level 2: iPhone from the Mac

Export `BUNDLE_ID`, `SIGN_IDENTITY`, `PROVISIONING_PROFILE`,
`SIGN_ENTITLEMENTS` and `DEVICE_ID` in your shell (keep the files outside
the repository), then in the same shell as level 1
([source](../../runtime/src/pal/ios/README.md#device)):

```sh
OUT_DIR="$work/device" runtime/ci/ios-build.sh iphoneos release 2>&1 | tee build-device.txt
codesign --verify --strict "$work/device/Tureen.app"
xcrun devicectl device install app --device "$DEVICE_ID" "$work/device/Tureen.app"
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID"
```

Expect the same **PASS** page on the phone.

## Level 3: Linux to Mac worker to iPhone

Set up the worker, launcher and tunnel as described in the
[worker guide](../../docs/guides/build-workers.md#linux-initiated-physical-device-check-unverified),
then on Linux:

```sh
runtime/ci/ios-device-check.sh > device-result.json
```

## Expected evidence

- Level 1: the build logs, the two `codesign --verify` results, and whether
  the release and dev pages show **PASS** and the edit appears.
- Level 2: the build log, the `devicectl` output with device names removed,
  and whether the phone shows **PASS**.
- Level 3: `device-result.json` from a successful run (only this JSON; do
  not share the IPA, which embeds provisioning data, or raw worker logs).
- macOS, Xcode, iOS and simulator versions, and the iPhone model.
- **Do not** include team IDs, bundle IDs you own, device IDs, UDIDs,
  certificate names, host names or SSH aliases.

## Where to put it

Open an issue with the **Platform test result** form and attach the files
after removing the identifiers above. Pull requests that add results under
`runtime/results/ios/` and update [RESULTS](../../runtime/RESULTS.md#phase-7)
are welcome; a maintainer reviews the **VERIFIED** marking.
