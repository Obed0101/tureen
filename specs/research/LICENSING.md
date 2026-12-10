# Licensing Research

Status: **Research** (snapshot 2026-12-08). Not legal advice. Decision record:
[ADR 0002](../decisions/0002-license.md). Shipped notices:
[THIRD_PARTY_NOTICES](../../THIRD_PARTY_NOTICES.md).

## 1. Dual licensing and contributor norms

| Topic | Finding | Tag / source |
|---|---|---|
| Rust | "primarily distributed under the terms of both the MIT license and the Apache License (Version 2.0), with portions covered by various BSD-like licenses" | VERIFIED <https://github.com/rust-lang/rust> README, 2026-12-08 |
| Tauri | Repo has `LICENSE`, `LICENSE-APACHE-2.0`, `LICENSE-MIT`, `LICENSE.spdx`. GitHub reports `tauri` and `wry` and `tao` as Apache-2.0 (single-ID detection), the contributing guide says "MIT-licensed". The files make it MIT OR Apache-2.0 | VERIFIED via `gh api repos/tauri-apps/tauri/contents` |
| Tauri contributor terms | CONTRIBUTING requires **signed commits** (GPG/SSH signature), mentions **no DCO and no CLA**. Inbound=outbound is implied but not stated | VERIFIED <https://raw.githubusercontent.com/tauri-apps/tauri/dev/.github/CONTRIBUTING.md> |
| MCP project | Moving MIT to Apache-2.0. New code and spec contributions are Apache-2.0, docs CC-BY-4.0. Contributions from authors who have not consented to relicense stay MIT | VERIFIED `modelcontextprotocol/modelcontextprotocol` CONTRIBUTING / LICENSE |
| DCO vs CLA | DCO (Signed-off-by trailer, `git commit -s`) is the lightweight norm (Linux kernel, many CNCF projects). A CLA is used when the steward needs relicensing power (for example for dual commercial licensing). For a permissive project with no relicensing plans, DCO or nothing is the norm. Rust and Tauri use neither a formal CLA nor a DCO | REPORTED (norms; no single source) |
| Contributor Covenant | Latest is **3.0** (site "Latest Version" link points to `/version/3/0`). GitHub releases still list 2.1 (2021-08-04) as the last tagged release, tags also include 3 | VERIFIED <https://www.contributor-covenant.org/version/> and `gh api .../tags`; 3.0 release date UNVERIFIED |

Recommendation: license `MIT OR Apache-2.0` (SPDX `MIT OR Apache-2.0`), files `LICENSE-MIT` and `LICENSE-APACHE`. Apache-2.0 gives the patent grant and MIT gives GPLv2 compatibility concerns relief (Apache-2.0 is incompatible with GPLv2 only, which matters little here). Use DCO (`Signed-off-by`) via a GitHub app or CI check, no CLA. Adopt Contributor Covenant 3.0.

## 2. Candidate dependency / reference code licenses

| Component | License | Tag / source |
|---|---|---|
| webview/webview | MIT (14.4k stars, pushed 2026-10-22) | VERIFIED `gh api` |
| saucer/saucer | MIT, "Copyright (c) 2023 Saucer" | VERIFIED |
| tauri-apps/wry, tao | Apache-2.0 per GitHub (REPORTED: dual MIT/Apache in older crates; check each repo's LICENSE files before copying) | VERIFIED for GitHub field |
| Microsoft.Web.WebView2 NuGet SDK (1.0.4370.26, 2026-11-21; prerelease 1.0.4438, 2026-12-08) | **BSD-3-Clause style**: redistribution of source or binary allowed, retain copyright, conditions and disclaimer, no use of Microsoft's name for endorsement | VERIFIED <https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4370.26/License> |
| WebView2Loader | Ship `WebView2Loader.dll` per arch, or statically link `WebView2Loader.lib` (single-exe guide exists). Evergreen Runtime is separate: preinstalled on Windows 11, "vast majority" of Windows 10; ~2 MB bootstrapper, `MicrosoftEdgeWebview2Setup.exe /silent /install`; Fixed Version is >250 MB | VERIFIED <https://learn.microsoft.com/en-us/microsoft-edge/webview2/concepts/distribution> (updated 2026-10-02). Runtime redistribution EULA not read: UNVERIFIED |
| WebKitGTK | WebKit's WebCore and WebKit are **LGPL-2.1** (file `LICENSE-LGPL-2.1` in WebCore) with BSD-licensed parts. Latest stable 2.54.4 (2026-12-02), unstable 2.55.1 | VERIFIED file exists; version from <https://webkitgtk.org/> (2026-12-08); detailed licence map REPORTED |
| GTK | LGPL-2.1-or-later (GNOME/gtk, file `COPYING`) | VERIFIED file name, text REPORTED |
| Zig (std and compiler) | MIT | VERIFIED `gh api` (ziglang/zig, last push 2025-11-27 on GitHub mirror, moved to Codeberg: REPORTED) |
| mitchellh/zig-objc | MIT | VERIFIED |
| marlersoft/zigwin32 | MIT (generated from Microsoft win32metadata, whose license is MIT, REPORTED) | VERIFIED GitHub field |
| SQLite | Public domain (blessing), SQLite repo has `LICENSE.md`; GitHub reports NOASSERTION | VERIFIED file present; public-domain status REPORTED |
| BLAKE3 | **CC0 or Apache-2.0** (files `LICENSE_A2`, `LICENSE_A2LLVM`, `LICENSE_CC0`); Apache-2.0 per GitHub | VERIFIED |
| zstd | **BSD OR GPLv2** (dual). Pick BSD | VERIFIED README |
| libsodium | ISC | VERIFIED (file header "ISC License, Copyright 2013-2026 Frank Denis") |
| Monocypher | CC0 or BSD-2-Clause | REPORTED, not fetched |
| minisign | ISC | VERIFIED |
| mDNS libs | `keepsimple1/mdns-sd` (Rust) Apache-2.0 OR MIT dual (GitHub shows Apache-2.0, 235 stars). Avahi is LGPL, Apple Bonjour/`dns_sd.h` is system API, Windows `DnsServiceBrowse` is a system API | VERIFIED mdns-sd GitHub field; others REPORTED |
| MCP SDKs | TypeScript SDK and Rust SDK (rmcp): Apache-2.0 transition (new code Apache-2.0, older MIT), GitHub shows NOASSERTION because of mixed licensing; Python SDK MIT | VERIFIED LICENSE heads for TS/Rust; Python via GitHub field |
| playwright-mcp | Apache-2.0 | VERIFIED |
| mobile-next/mobile-mcp | Apache-2.0 | VERIFIED |
| appium | Apache-2.0 (appium 4.0.2, 2026-11-27) | VERIFIED |
| appium/WebDriverAgent | BSD (Facebook-era "BSD License for WebDriverAgent", with PATENTS history; GitHub shows NOASSERTION) | VERIFIED LICENSE head |
| go-ios | MIT | VERIFIED |
| scrcpy | Apache-2.0 (v5.0.1) | VERIFIED |
| ios-webkit-debug-proxy | BSD (Google, 2012) | VERIFIED README |

## 3. Reuse constraints for a permissive project

- **Safe to vendor or link statically:** MIT/BSD/ISC/Apache-2.0/CC0 items: webview/webview, saucer, wry, tao, zig-objc, zigwin32, SQLite, BLAKE3, zstd (choose BSD), libsodium, Monocypher, minisign, WebView2 SDK (BSD, keep notice), MCP SDKs, mdns-sd. Ship a `THIRD_PARTY_NOTICES` file.
- **WebKitGTK/GTK (LGPL-2.1):** engineering-solvable, not impossible. Linking **dynamically** against the system `libwebkitgtk`/`libgtk` is the normal case and keeps Tureen permissive. Obligations: don't statically link or bundle modified copies without offering relinking; if you ship the libraries in a package (AppImage, Flatpak runtime), give notice and source offer. Tureen's own code stays MIT/Apache. Use `dlopen` or dynamic linking, never vendor GTK/WebKit. (REPORTED: standard LGPL guidance. Not legal advice.)
- **Apache-2.0 plus GPLv2:** Apache-2.0 is incompatible with GPLv2-only, compatible with GPLv3. Only matters if someone embeds Tureen in a GPLv2-only product. The dual MIT OR Apache-2.0 offer removes this.
- **Copy-vs-link for reference code:** reading wry or saucer to learn the approach is fine. Copying Apache-2.0 code (wry, tao) requires preserving NOTICE and marking changes. Copying MIT code requires only the notice. Avoid copying code from GPL-licensed projects (GPLv2 option of zstd, any GPL WebKit-derived Linux tooling).
- **WebDriverAgent:** BSD with an older patent clause history. Check the actual `LICENSE` and `PATENTS` before bundling. Bundling a prebuilt WDA also needs Apple signing, so consider using it as an external tool, not a bundled one.
- **WebView2 Runtime EULA:** the Runtime is Microsoft software with its own terms. The Evergreen bootstrapper is provided for redistribution (documented above), but read the terms before bundling the Fixed Version (UNVERIFIED).
