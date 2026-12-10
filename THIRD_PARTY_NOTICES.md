# Third-Party Notices

Tureen is licensed under MIT OR Apache-2.0. This file lists third-party
components that the repository includes, that the build fetches and links,
or that the binaries use from the system. License analysis:
[LICENSING](specs/research/LICENSING.md).

## Included texts

| Item | License | Use |
|---|---|---|
| Contributor Covenant 3.0 | CC BY-SA 4.0 | Adapted in [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) |
| Apache License 2.0 text | — | [LICENSE-APACHE](LICENSE-APACHE) |

## Linked into Tureen binaries

The build fetches these sources at configure time with pinned SHA-256 hashes
([`deps.cmake`](runtime/cmake/deps.cmake)) or takes them from the
WebView2 NuGet package.

| Component | Version | License (option used) | Linked into |
|---|---|---|---|
| [Zstandard](https://github.com/facebook/zstd/blob/v1.5.7/LICENSE) | 1.5.7 | BSD-3-Clause (of BSD OR GPL-2.0) | `tureen-runtime` (decoder), `tureen` and `tureen-release` (encoder and decoder) |
| [BLAKE3](https://github.com/BLAKE3-team/BLAKE3/blob/1.8.9/LICENSE_CC0) | 1.8.9 | CC0-1.0 (of CC0-1.0 OR Apache-2.0 OR Apache-2.0 WITH LLVM-exception) | `tureen`, `tureen-release`, Linux runtimes built with the updater module |
| [Microsoft WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4370.26/License) loader | 1.0.4370.26 | BSD-3-Clause style | Windows executables (static loader) |

The runtime release ships [`runtime/NOTICES.txt`](runtime/NOTICES.txt) as
`THIRD_PARTY_NOTICES.txt`, and `tureen build` copies it into every packaged
app, which meets the binary-redistribution clause of the BSD licenses above.

## Used from the system, not redistributed

| Component | License | Use |
|---|---|---|
| OpenSSL 3 | Apache-2.0 | TLS and Ed25519 in the `tureen` CLI on Linux, and Ed25519 for the `updater` module in Linux runtimes (dynamic) |
| zlib | Zlib | gzip output of `tureen build` on Linux (dynamic) |
| GTK 3, WebKitGTK, libsoup, GLib | LGPL-2.1 or later | Linux WebView, dialogs, clipboard, menus, D-Bus notifications and tray, and the `http` module, **linked dynamically, never bundled** |
| WebView2 Runtime | Microsoft terms | Windows WebView, installed with Windows or by the user |
| WKWebView, Cocoa | Apple terms | macOS WebView, part of the OS |

## Formats and tools

| Item | License | Use |
|---|---|---|
| minisign signature format | ISC (reference tool) | Format of release manifest signatures; Tureen verifies it with OpenSSL and uses the `minisign` tool only to sign in CI |

The [release inventory](runtime/ci/release-deps.json) declares build
dependencies per artifact. The [generator](runtime/ci/release_sbom.py) adds
ELF or PE imports and validates both JSON sidecars before attestation.
