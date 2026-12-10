# Remote Development: Discovery, Pairing, Installation and Workers

Status: **Draft** (Phase 0). Security requirements live in
[DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md); platform research
in [AUTOMATION_LANDSCAPE](../research/AUTOMATION_LANDSCAPE.md). Statements
marked REPORTED or UNVERIFIED must be validated in Phase 1 before they become
requirements.

## Entities

| Entity | Definition |
|---|---|
| **Host** | The developer's machine running `tureen` and the daemon |
| **Device** | A machine or phone where the app runs (may also be the host) |
| **Worker** | A machine that builds, signs or packages on the host's behalf |
| **Session** | A dev session for one project, spanning N devices |
| **App instance** | A running process of the app on a device |

Devices and workers have stable IDs (`dev_…`, `wrk_…`) derived from their
public keys, plus user-chosen labels.

## Device discovery

Discovery finds candidates; it never grants access.

| Method | How | Platforms | Notes |
|---|---|---|---|
| Local | The host itself | All desktop | Always available |
| USB | `adb devices` (Android); usbmuxd/CoreDevice (iOS) | Android: any host. iOS: macOS; Linux via usbmuxd tooling (REPORTED) | No network needed |
| Emulators/simulators | `emulator -list-avds`, `xcrun simctl list` | Android: any host; iOS sim: macOS | Started on request |
| mDNS / DNS-SD | Devices running a dev runtime or the preview app advertise `_tureen._tcp` with only a random instance ID and protocol version in TXT records | Bonjour/`NWBrowser`, Android `NsdManager`, Avahi, Windows `DnsServiceBrowse` | Never put secrets or project names in TXT records |
| QR | Host shows QR; device scans it | All with a camera | Works when multicast is blocked |
| Manual | `tureen devices add 192.168.1.20:47100` or a hostname | All | For VLANs, WSL2, containers |
| Overlay networks | Tailscale/WireGuard names | All | Optional; treated as a manual address |

Rules:

- **No network scanning.** Tureen does not sweep IP ranges or probe ports.
  Discovery is passive (mDNS browse) or explicit (QR, manual, USB).
- mDNS advertisement happens only while the dev runtime is in pairing or
  session mode, never in release builds.
- Known limits, documented in `tureen doctor`: multicast blocked on guest and
  corporate Wi-Fi, client isolation, VLANs, WSL2 NAT, Docker; iOS requires
  `NSLocalNetworkUsageDescription` and `NSBonjourServices` in the dev runtime;
  Android multicast lock for some libraries (REPORTED).

`tureen devices --json` output:

```json
{"devices":[
  {"id":"dev_4f2a","label":"pixel-8","platform":"android","transport":"usb","paired":true,"state":"online","runtime":"0.3.1-dev"},
  {"id":"dev_91c0","label":"ipad","platform":"ios","transport":"lan","paired":false,"state":"discoverable"}
]}
```

## Pairing

Detailed cryptographic requirements: [DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#identities-and-pairing).

```mermaid
sequenceDiagram
  participant H as Host (tureen pair)
  participant D as Device (dev runtime / preview)
  H->>H: generate one-time secret, expiry 2 min
  H-->>D: QR: host key fingerprint + secret + addresses
  D->>H: handshake pinned to fingerprint, proves secret
  H->>D: host identity, project, requested roles
  D->>D: user confirms on device (shows host label + fingerprint words)
  H->>H: user confirms on host (shows device label + fingerprint words)
  H-->>D: long-term keys stored in OS credential stores
```

- Code pairing (no camera): 6–8 digits, standard PAKE, rate limited. Not
  offered until a maintained RFC 9382 SPAKE2 or CPace implementation exists
  ([ADR 0006](../decisions/0006-pairing-channel.md)).
- The handshake is TLS 1.3 with mutual authentication and pinned keys.
- USB pairing: physical connection plus confirmation on the device counts as
  the out-of-band channel; still produces the same long-term keys.
- Grants are per project and role; default roles for a paired device:
  `observe`, `inspect`, `interact`, `install`.
- Pairing persists until revoked (`tureen unpair`, or "forget host" in the
  device UI).

## Installing on devices

| Platform | Dev build install path | From Linux | From Windows | From macOS |
|---|---|---|---|---|
| Android | `adb install` (USB or wireless debugging, Android 11+) | Yes | Yes | Yes |
| iOS (device) | Signed with the developer's certificate and provisioning profile containing the device UDID; installed with `devicectl` (Xcode 15+) | Build/sign on a macOS worker; USB install via usbmuxd tooling (REPORTED, iOS 17+ needs a tunnel) | Same as Linux | Yes |
| iOS (simulator) | `simctl install` | No | No | Yes |
| macOS | Copy `.app` to the device over the paired channel and launch | Build/package yes; run on a Mac device | Same | Yes |
| Windows | Copy and launch, or MSIX with Developer Mode | Yes (package) | Yes | Yes (package) |
| Linux | Copy AppImage/tarball and launch | Yes | Yes | Yes |

Install once, then update without reinstall at levels 1–3
([LIVE_RELOAD](LIVE_RELOAD.md#update-levels)).

Desktop devices run a small **device agent** (the dev runtime itself, or
`tureen device serve` for receiving installs) that only accepts operations
from paired hosts with the `install` role, and only installs into a
per-project directory.

## Build workers

A worker is any machine that can run `tureen worker serve` and is reachable
over **SSH** (default) or the **paired channel**.

```sh
tureen workers add mac-mini --ssh dev@mac.example.com    # uses the user's SSH config and keys
tureen workers add ci-mac --paired                       # pair like a device, role `build`
tureen build --target ios-arm64 --worker mac-mini
```

How it works:

1. The host computes the build inputs (frontend bundle, `tureen.json`,
   lockfile, native plugin sources) and their hashes.
2. Only missing content is uploaded (content-addressed, like the store).
3. The worker uses its own store for runtimes and its own toolchains (Xcode,
   Android SDK, MSVC, Zig) — the host never needs them.
4. Results (artifacts, logs, SBOM) stream back; the job is reproducible from
   its manifest.
5. Signing on a worker uses that worker's keychain or a configured HSM; keys
   never leave the worker. Requires the `sign` role and human confirmation.

Capabilities declared by each worker (detected, not configured by hand):

```json
{"id":"wrk_mac","os":"macos","arch":"arm64","xcode":"26.1","signing":["apple-development","developer-id"],"targets":["macos-*","ios-*"],"concurrency":2}
```

Worker sandboxing: each job runs in a per-job directory under the worker's
Tureen data path, with a clean environment, a time limit and a disk quota.
Jobs cannot read other jobs' directories. Running untrusted projects on a
shared worker is out of scope for the first version (documented).

### Ephemeral build machines and CI

Workers are the same mechanism used by CI and by ephemeral build machines.
Project policy for the Tureen repository itself: compile and run prototypes
on disposable build machines or CI runners, not on long-lived shared servers.

## Development across the Internet

Default: everything is LAN or USB. For remote devices:

| Option | Status |
|---|---|
| SSH port forwarding of the paired channel | P1, documented recipe |
| Tailscale / WireGuard | P1, works as manual addresses |
| Self-hosted relay (`tureen relay serve`) forwarding encrypted paired-channel traffic it cannot read | P2 |
| Hosted relay service | Not planned |

The relay sees only ciphertext and connection metadata; end-to-end
authentication remains between host and device keys.

## Acceptance criteria (Phase 7)

- Pair an Android device by QR on the same Wi-Fi in under 30 s.
- Pair over USB with no network.
- Install a dev build on Android from Linux, macOS and Windows hosts.
- Build and install an iOS dev build from a Linux host using a macOS worker.
- No component listens on a non-loopback interface unless a pairing or
  device session is active, verified by a test that lists sockets.

## Linux static preview commands

Start `tureen pair` in the project directory. The default offer uses a
local IPv4 interface. Use `--bind IPv4:port` to select it explicitly.
Scan the terminal QR and pass the decoded line to `tureen-dev-runtime
--pair` on standard input. Both terminals prompt before recording trust.
For an explicitly managed private pipe, `--payload` writes the decoded
offer instead of rendering it. Do not log it or pass it on a command line.

For USB, `tureen pair --usb` uses an attached Android device via
`adb -d reverse` and binds the host to loopback. It does not enable
wireless debugging. The [Android dev host](../../runtime/android/HOST.md#pair-a-static-preview-dev-apk-android-10-or-later)
implements the device protocol; physical Android pairing is **UNVERIFIED**.

On a paired Linux device, start
`tureen-dev-runtime --serve APP_ID DEVICE_IPV4:PORT`. While waiting for
the session, it publishes a random DNS-SD instance with version-only TXT
through Avahi. Browse with `tureen devices --discover` or bypass multicast
by supplying the address directly. Guest Wi-Fi isolation and VLANs can
prevent discovery or connections. A discovery result is never a grant.

On the host, run `tureen dev --devices IP1:PORT1,IP2:PORT2`.
The static preview transfers snapshots of a dedicated public frontend
directory, not the project root. Only put public assets there. Snapshots
are held in memory; previews have no native module permissions. CSS edits
swap stylesheet links; other asset edits reload the page. This transport
does not implement Vite WebSocket proxying or mobile installation.

Use `tureen devices --json` and `tureen unpair dev_PIN` in the same
project. On the device use `tureen-dev-runtime --forget APP_ID HOST_PIN`.
Linux identities require an unlocked Secret Service; no plaintext private
key fallback exists. Required development packages on Debian are
`libsecret-1-dev`, `libqrcodegen-dev` (MIT QR encoder) and OpenSSL 3.
DNS-SD additionally needs a running Avahi daemon and `avahi-utils`.

### Linux preview wire format (version 1)

The offer is UTF-8 JSON (up to 1024 bytes). Its six required fields are
`v` (integer 1), `pin` (64 lowercase hexadecimal digits, SHA-256 of
DER SubjectPublicKeyInfo), `secret` (32 lowercase hexadecimal digits),
`address` (one IPv4 address and port), `project` (app ID), and `expires`
(Unix seconds). Reject duplicate keys, unknown fields, expired offers,
and offers valid for more than another 120 seconds. The secret belongs
inside the pinned TLS connection, never in an address or service record.

Over TLS, each frame has a four-byte unsigned big-endian length followed
by that many bytes. There is no newline or trailing NUL. The global cap
is 16 MiB; individual handshake fields have tighter limits.

1. **Enroll:** device connects to host and verifies the offer's SPKI pin.
   Host requires the device certificate but learns its pin in this exchange.
   Device sends the secret as a frame. After successful proof, host burns
   the offer, closes the listener and asks for local confirmation. Only
   then does it store the grant and reply `paired`. Device persists the
   host pin only on that reply.
2. **Start preview:** the device explicitly serves; the host connects.
   Both endpoints verify TLS 1.3, the peer's P-256 certificate and a pin
   authorized for this project. The host sends the app ID. There is no
   unpinned session-handshake mode.
3. **Update:** host sends a positive decimal revision as one frame, then a
   [stored asset pack](../core/RUNTIME_DISTRIBUTION.md#asset-packing)
   as another. In this transport its manifest field holds the agreed app
   ID, not a native permissions manifest. The device requires an increasing
   revision, stored entries and an index page. After the page acknowledges
   applying it, the device echoes the decimal revision. Each device has an
   independent stream. If it falls behind, send the newest full snapshot.
4. **Liveness and revocation:** `ping` elicits `pong`. The host rechecks
   the grant between updates and heartbeats. Active revocation sends
   `revoked`; a disconnected device may retain its local pin, but cannot
   authenticate a new session at the host. Reconnection requires a new
   mutual TLS handshake and starts from a full snapshot.

### Linux evidence

**VERIFIED** on a disposable builder: two independent Linux dev runtime
profiles paired and displayed the same CSS changes in WebKit over real TCP
and TLS 1.3. Across 12 edits, time from starting the write to observing
the new computed style in **both** windows was **110.6 ms p50** and
**122.2 ms p95** ([benchmark output](../../runtime/results/pairing/linux-static.json)).
Both devices used the same machine's non-loopback IPv4 address. This
meets the 1 s target for that setup, not a physical Wi-Fi measurement.

The integration check also rejected a wrong host pin, checked mode 0600
on project grant files, exercised adb reverse arguments with a stand-in,
sampled a default local session for network listeners, and observed both
device listeners close after revocation. Physical USB, mobile camera QR
scanning and cross-host multicast discovery remain **UNVERIFIED**.
