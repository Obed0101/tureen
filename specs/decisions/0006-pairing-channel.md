# 0006. Pairing and device channel

- Status: **Accepted** (2026-12-10), subject to the security review required
  for [DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md) changes
- Date: 2026-12-10

## Context

Development features connect the host (CLI and daemon) to devices and build
workers: live reload, install, inspector, MCP. After pairing, every
connection needs an authenticated, encrypted channel. The draft security
spec left two options open: the **Noise Protocol Framework** or **TLS 1.3
with pinned keys and mutual authentication**
([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#identities-and-pairing)).
The criterion was "available audited implementations for every target".
Tureen must not design its own cryptography.

Constraints:

- The host side is the C++ CLI and daemon
  ([ADR 0004](0004-runtime-language.md), [ADR 0005](0005-cli-language.md)).
- Device sides are dev runtimes on Linux, Windows, macOS, iOS and Android.
- Release builds contain no pairing code (SEC-9 in
  [REQUIREMENTS](../product/REQUIREMENTS.md)), so library size matters only
  for dev builds and the CLI.
- Live reload and MCP use HTTP and WebSocket.

## Options considered

1. **Noise** (`XX` for first contact, `IK` afterwards,
   25519/ChaChaPoly/BLAKE2).
2. **TLS 1.3**, mutual authentication, each side pinning the other's public
   key learnt at pairing.

## Evidence

| Fact | Status |
|---|---|
| Noise revision 34 (2018) is the latest specification published on noiseprotocol.org. | REPORTED, see [AUTOMATION_LANDSCAPE](../research/AUTOMATION_LANDSCAPE.md#recommended-crypto-for-tureen-pairing-tureen-recommendation-grounded-in-standards) |
| The main C implementation, `noise-c`, has no GitHub releases; its last push was 2024-07-18. We found no public audit. | VERIFIED (GitHub API, 2026-12-10); audit: no evidence |
| No operating system offers Noise as a platform API. | no evidence of one |
| OpenSSL 3.2 added TLS raw public keys (RFC 7250). OpenSSL 3.x is Apache-2.0. | VERIFIED (OpenSSL NEWS, licence page) |
| Android 10 and later enable TLS 1.3 by default in the platform TLS stack. | VERIFIED (Android 10 behaviour changes) |
| Apple's Network framework lets an app verify the peer itself with `sec_protocol_options_set_verify_block` (iOS 12, macOS 10.14 and later). | VERIFIED (Apple documentation) |
| adb pairs Android devices with SPAKE2 from BoringSSL, then uses TLS. | VERIFIED (AOSP `pairing_auth.cpp`) |
| BoringSSL's SPAKE2 follows `draft-irtf-cfrg-spake2-02`, not RFC 9382, and BoringSSL does not promise a stable API to third parties. | VERIFIED (BoringSSL `curve25519.h`, README) |
| CPace is still an Internet-Draft (`draft-irtf-cfrg-cpace-21`, 2026-11-20). | VERIFIED (IETF datatracker) |

## Decision

1. **Channel: TLS 1.3 only**, with mutual authentication. Each side has a
   long-term key in the OS credential store and a self-signed certificate
   for it. Each side pins the other's SPKI hash learnt at pairing. No CA,
   no system trust store, no TLS 1.2 fallback.
2. **Key type: ECDSA P-256** for TLS identities, because every TLS stack
   listed below supports it. Ed25519 stays allowed for signatures outside
   TLS (release verification).
3. **Libraries** (no custom cryptography, no custom TLS):
   - CLI, daemon and desktop dev runtimes: OpenSSL 3, a supported LTS
     release. Raw public keys (RFC 7250) may replace self-signed
     certificates where both ends use OpenSSL 3.2 or later.
   - iOS and macOS dev runtimes: Network framework TLS with a verify block
     that checks the pin.
   - Android dev runtime: the platform TLS stack (TLS 1.3 from Android 10)
     with a trust manager that checks the pin.
4. **QR pairing** keeps the draft design. The QR code carries the host SPKI
   hash, a one-time secret of at least 128 bits, addresses and an expiry.
   The device opens a TLS connection pinned to that hash and sends the
   secret and its own certificate inside it. The host records the device
   pin. No PAKE is needed: the camera scan is the authenticated channel.
5. **USB pairing** uses the same exchange over the USB transport.
6. **Code pairing** (6–8 digits) needs a PAKE. It ships only when a
   maintained implementation of RFC 9382 SPAKE2, or of CPace once it is an
   RFC, exists for the host and the devices, and after a security review.
   Until then Tureen offers QR and USB pairing only. BoringSSL's draft-02
   SPAKE2 is not used.
7. **Noise is rejected** for now: no maintained, audited C or C++
   implementation was found, no platform provides it, and HTTP and
   WebSocket would need an extra layer. This can be revisited with new
   evidence.

## Consequences

- One protocol for every connection. HTTP, WebSocket and MCP Streamable
  HTTP run unchanged over the channel.
- Dev runtimes on Apple and Android platforms add no TLS library; desktop
  dev runtimes and the CLI depend on OpenSSL. Release builds do not.
- Pinning replaces the system trust store, so platform rules for local
  networks (App Transport Security, Android network security configuration)
  must allow the connection. Phase 7 verifies this on devices.
- [DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#identities-and-pairing)
  is updated to this decision. Changing it needs a new ADR.

## Sources

All fetched 2026-12-10 and listed in
[RESEARCH_SOURCES](../research/RESEARCH_SOURCES.md#standards-security-and-licensing).

- [noise-c repository metadata](https://api.github.com/repos/rweather/noise-c)
- [OpenSSL NEWS](https://github.com/openssl/openssl/blob/master/NEWS.md),
  [OpenSSL licence](https://openssl-library.org/source/license/)
- [Android 10 behaviour changes](https://developer.android.com/about/versions/10/behavior-changes-all)
- [`sec_protocol_options_set_verify_block`](https://developer.apple.com/documentation/security/sec_protocol_options_set_verify_block(_:_:_:))
- [adb `pairing_auth.cpp`](https://android.googlesource.com/platform/packages/modules/adb/+/refs/heads/main/pairing_auth/pairing_auth.cpp)
- [BoringSSL `curve25519.h`](https://github.com/google/boringssl/blob/main/include/openssl/curve25519.h),
  [BoringSSL README](https://github.com/google/boringssl/blob/main/README.md)
- [RFC 9382 (SPAKE2)](https://datatracker.ietf.org/doc/rfc9382/),
  [CPace draft](https://datatracker.ietf.org/doc/draft-irtf-cfrg-cpace/)
