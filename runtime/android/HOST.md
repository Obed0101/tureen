# Android debug hosts

The packed host reads `assets/app.tpak` from its own APK. One Activity owns
one WebView. The WebView uses `https://tureen.localhost/` for a non-opaque
origin. The interceptor translates requests to `tureen://app/`; the C++
runtime supplies status, headers, MIME type and bytes. The packed flavor
does not request Internet permission.

The [AndroidX WebKit bridge](https://developer.android.com/reference/androidx/webkit/WebViewCompat)
provides document-start injection, a browser-supplied origin, a main-frame
flag and document-bound replies. Both required features must be present.
There is no fallback to a JavaScript interface exposed to every frame.
Requests under `/__tureen/` cannot invoke native operations through the
interceptor. Binary IPC, native streams, additional windows and desktop
services are not implemented by this host. Only the dev APK includes the
separate **Tureen Pair** launcher activity.

## Build on a disposable Linux worker

Run from the repository root:

```sh
STAGES=android runtime/ci/linux.sh
```

The default input is a small pack whose page tests a denied IPC call. To
package another app, set `APP_PACK` to its v1 pack before running the
script. Supply a minimal-profile pack (one window and no module settings).
The products are debug APKs, not store releases. Gradle resolves WebKit
and its transitive dependencies and runs the Java, dex, packaging and
debug-signing steps. The NDK build is independent of Gradle.

## Preview a frontend change

Start a local frontend dev server with live reload enabled. With a chosen
test emulator serial in `SERIAL` and the server's port in `PORT`:

```sh
adb -s "$SERIAL" reverse tcp:5173 "tcp:$PORT"
adb -s "$SERIAL" install -r runtime/results/android/dev.apk
adb -s "$SERIAL" shell am start -n dev.tureen.host.dev/dev.tureen.host.Host
```

The dev host loads the manifest's entry path from the forwarded loopback
origin. Use the same port for the frontend and its WebSocket client, or set
the client's port to 5173. Reloads come from the dev server, not a second
listener in the Activity. This is an **unpaired preview**: it grants no
native capabilities, even if the pack has them. The desktop control socket
and manifest hot replacement are not connected to this preview.

## Pair a static preview (dev APK, Android 10 or later)

1. In the project directory, run `tureen pair` for Wi-Fi, or
   `tureen pair --usb` for an authorized physical USB device with networking
   disabled. USB uses the CLI's temporary adb reverse mapping.
2. Open **Tureen Pair**, not the loopback launcher. Tap **Scan QR** with
   the trusted ZXing Barcode Scanner app installed. The
   [scan intent](https://github.com/zxing/zxing/blob/master/android/src/com/google/zxing/client/android/Intents.java)
   requests QR only and disables scan history. The dev APK requests
   no camera permission and bundles no scanner. Alternatively, use
   `--payload` on the host and paste the complete offer into the masked
   input over a private path. Do not log or save the offer. Scanning and
   pasting both lead to the same confirmation.
3. Check the project, host endpoint and full host fingerprint, then tap
   **Trust this host**. Compare the displayed device fingerprint with the
   CLI prompt before confirming there. The offer expires after 120 s.
   The client records the grant only after the pinned peer replies
   `paired`. The stable P-256 signing key and project/host grant records
   live in the app's Android Keystore. There is no trust-store fallback.
4. Select the paired project's **Start static preview**. On Wi-Fi enter
   the phone's specific IPv4 address and a free port; use that endpoint
   with `tureen dev --devices IP:PORT` on the host. For USB, keep the
   device bind at `127.0.0.1:47101`, create an explicitly selected
   `adb -s "$SERIAL" forward --no-rebind tcp:47101 tcp:47101`, and pass
   `127.0.0.1:47101` to the CLI. Remove that forward with
   `adb -s "$SERIAL" forward --remove tcp:47101` when finished. It is
   distinct from the temporary **reverse** used for enrollment.
5. Use a dedicated public static frontend directory containing
   `index.html`. The phone checks the pinned client certificate, project
   and increasing revision. It keeps stored pack entries in memory.
   CSS-only changes swap stylesheets; other edits reload the page.
   A revision is acknowledged after a WebView visual-state callback,
   not when the pack arrives. This is not a display latency measurement.
   The preview has no Tureen bridge or native capabilities.

The app does not discover or scan endpoints. It opens a listener only
after **Start static preview**, and closes it after the handshake. Stop,
backgrounding or leaving the activity closes the connection. Start another
preview explicitly after disconnect. **Forget host** removes local trust;
`tureen unpair` removes host trust and sends revocation to a connected
device. Neither enrollment nor a stored grant starts a background service.

### Evidence boundary

**VERIFIED on a Linux builder:** `STAGES=android` built and verified the
signatures of both debug APKs for arm64-v8a and x86_64. Four native host
tests passed. The [JVM/JNI wire tests](../results/android/pair-wire.txt)
and [TLS tests](../results/android/pair-trust.txt) passed, including a
loopback exchange with the Linux OpenSSL channel: enrollment, two
acknowledged revisions, heartbeat and revocation. The JVM used a test
identity and a test renderer, not Android Keystore or a WebView.

With usable KVM the boot probe installs both APKs, checks the packed smoke
page, then checks a forwarded fixture in `dev.tureen.host.dev/dev.tureen.host.Host`.
Install and launch were [**SKIPPED**](../results/android/boot.txt) on this
builder because KVM was unavailable.

**UNVERIFIED on Android hardware:** QR and paste enrollment, Keystore
persistence across restart, Linux-to-Android TLS, offline USB, WebView
painting, revocation and listener teardown. No phone pairing time,
Wi-Fi p95 or cross-host install result is claimed. Pairing changes require
maintainer security review.
