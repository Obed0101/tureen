---
title: "Help wanted: install, pair and live-reload on an Android phone (USB and Wi-Fi)"
labels: "help wanted, needs-hardware, platform/android"
---

The Android debug APKs build and pass signature checks, and the pairing
protocol passed against a JVM receiver on Linux. **Nothing has run on a
phone**: install, QR pairing, USB pairing without a network and live reload
are **UNVERIFIED** ([results](../../runtime/RESULTS.md#phase-7),
[host guide](../../runtime/android/HOST.md#evidence-boundary)). These are
the open [Phase 7 gates](../../specs/devloop/REMOTE_DEVELOPMENT.md#acceptance-criteria-phase-7).

## What you need

- An Android 10 or later phone with USB debugging enabled, and a USB cable.
  An emulator does not close these gates.
- A Linux desktop (Debian 13 or Ubuntu 24.04) on the same Wi-Fi as the
  phone, with `adb`, an unlocked Secret Service keyring (for example GNOME
  Keyring) and the build packages below. Guest Wi-Fi and client isolation
  block the connection.
- The ZXing Barcode Scanner app on the phone, or use the paste flow.
- Optional: a macOS or Windows machine with `adb` for the install check.
- About an hour, most of it for the first build.

## Commands

Build the APKs on a **disposable** Linux machine or VM (the script
downloads the Android SDK and NDK with pinned checksums):

```sh
git clone https://github.com/Obed0101/tureen.git && cd tureen
STAGES=android runtime/ci/linux.sh   # writes runtime/results/android/{packed,dev}.apk
```

Build the CLI with pairing support on the Linux desktop:

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config libwebkit2gtk-4.1-dev \
  libsoup-3.0-dev libssl-dev zlib1g-dev libsecret-1-dev libqrcodegen-dev
cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
export PATH="$PWD/build:$PATH"
```

### 1. Install

With the phone on USB and `SERIAL` set to its `adb devices` serial:

```sh
adb -s "$SERIAL" install -r runtime/results/android/packed.apk
adb -s "$SERIAL" install -r runtime/results/android/dev.apk
```

Open the packed app and note what the page shows. Repeat the two
`adb install` commands from macOS and Windows if you have them.

### 2. Pair over Wi-Fi by QR

Create a project with a dedicated static frontend directory (the preview
refuses the project root):

```sh
tureen create phone-test --template vanilla && cd phone-test
tureen pair
```

On the phone open **Tureen Pair**, tap **Scan QR**, compare fingerprints
and confirm on both sides
([steps](../../runtime/android/HOST.md#pair-a-static-preview-dev-apk-android-10-or-later)).
Time it from starting `tureen pair` to the `paired` result. Repeat five
times with `tureen unpair dev_PIN` in between.

### 3. Pair over USB with no network

Turn off Wi-Fi and mobile data on the phone, and disconnect the Linux
machine from the network. Then run `tureen pair --usb` and pair again.
Note whether it succeeds.

### 4. Live reload

On the phone tap **Start static preview** and enter its Wi-Fi IPv4 address
and a free port. On Linux run `tureen dev --devices PHONE_IP:PORT`. Edit a
CSS rule in the frontend directory 20 times and note whether each change
appears. There is no automated phone latency harness yet. If you can,
film the screen and the terminal with a high frame rate camera and count
frames from the save to the change. Repeat over USB with the
`127.0.0.1:47101` forward from the host guide.

Run `tureen devices --json` before and after `tureen unpair dev_PIN` and
check that the phone stops receiving updates.

## Expected evidence

- Install output from each host (`Success`) and what the packed page shows.
- Five QR pairing times; the gate is under 30 s each.
- USB pairing result with all networks off.
- Live reload: how many of 20 CSS edits appeared, and per-edit latency if
  filmed (gate: p95 under 1 s). Say how you measured.
- `tureen devices --json` before and after unpairing.
- Phone model, Android version, Android System WebView version (Settings →
  Apps), host OS and Wi-Fi band. **Do not** include serial numbers, IP
  addresses, device fingerprints or pairing offers.

## Where to put it

Open an issue with the **Platform test result** form and attach the text
output. Remove serials, addresses, fingerprints, user names and local paths
first. Pull requests that add a summary under `runtime/results/android/`
and update [RESULTS](../../runtime/RESULTS.md#phase-7) are welcome; a
maintainer reviews the **VERIFIED** marking.
