<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/brand/tureen-wordmark-dark.svg">
    <img src="assets/brand/tureen-wordmark.svg" alt="Tureen" width="256" height="64">
  </picture>
</p>

<p align="center"><strong>Web apps, natively served.</strong></p>

<p align="center">
  <a href="https://github.com/Obed0101/tureen/actions/workflows/runtime.yml"><img alt="runtime CI" src="https://github.com/Obed0101/tureen/actions/workflows/runtime.yml/badge.svg?branch=main"></a>
  <a href="https://github.com/Obed0101/tureen/actions/workflows/docs.yml"><img alt="docs CI" src="https://github.com/Obed0101/tureen/actions/workflows/docs.yml/badge.svg?branch=main"></a>
  <a href="#license"><img alt="License: MIT OR Apache-2.0" src="https://img.shields.io/badge/license-MIT%20OR%20Apache--2.0-2F6F62"></a>
  <img alt="Status: pre-release" src="https://img.shields.io/badge/status-pre--release-E07A3F">
</p>

Tureen is an open source framework for building desktop and mobile
applications with web technologies on the operating system's own WebView.
The application is data; the runtime is a prebuilt, shared, signed host. Every
development capability — live reload on paired devices, inspection, testing,
remote build workers — is exposed through one versioned protocol, usable by
humans and coding agents through a JSON CLI and a built-in MCP server.

> [!WARNING]
> **Pre-release. There is no signed CLI, runtime or SDK release yet.**
> The code works end to end on Linux. Windows, macOS, Android and iOS are
> implemented to different degrees but have not been run on real hardware.
> Every performance or security claim is a hypothesis until a linked
> benchmark or audit says otherwise.

## What works today

Status per platform, taken from the [runtime results](runtime/RESULTS.md).
**VERIFIED** means a recorded run on a disposable builder with evidence in
[`runtime/results/`](runtime/results/); **UNVERIFIED** means the code exists
but nobody has run it on that platform yet.

| Platform | Status | What is verified | What is missing |
|---|---|---|---|
| Linux x64 (WebKitGTK) | **VERIFIED** | Runtime, unit and fuzz tests, reference apps under Xvfb, `tureen dev` with live reload, inspector, agent commands and MCP server, the 14 standard modules, `tureen build`, signed runtime store, deb, rpm, AppImage and tar.gz packages | Runs in real desktop sessions (not Xvfb) and on distributions other than the Debian 13 builder |
| Windows x64 (WebView2) | **Partly VERIFIED** | Cross-builds with clang-cl and mingw-w64, PE hardening flags, unit tests and some CLI commands under Wine | **UNVERIFIED**: the apps on a real Windows host. **Not implemented**: `tureen dev`, `tureen build` and the desktop services of the standard modules |
| macOS (WKWebView) | **UNVERIFIED** | Nothing: the platform layer has not been compiled | A Mac to build and run it |
| Android | **Partly VERIFIED** | Debug APKs build and pass manifest and signature checks; pairing protocol tested against a JVM receiver on Linux | **UNVERIFIED**: install, QR and USB pairing and live reload on a phone |
| iOS | **UNVERIFIED** | Worker contract tests against Apple tool stand-ins on Linux | A Mac with a signing identity and an iPhone |

Not done yet: a signed, published release (signing is rehearsed with a
throwaway key only) and an independent security audit
([audit scope](specs/security/AUDIT_SCOPE.md)). Phase by phase status is in
the [roadmap](ROADMAP.md).

### Measurements

The only cross-framework comparison so far is one `hello` app on one Linux
machine, against Tauri v2
([report](benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md)). On that
machine the Tureen deb was 219,044 B against 3,108,444 B (Tauri default)
and 1,434,618 B (Tauri optimized), and idle memory was within the 1.10×
limit. Tureen's first paint was **slower** than both Tauri profiles. Two of
the six 1.0 success criteria are met on Linux; none is met on every
platform. No result on Windows, macOS or a phone follows from this report.

## Install

There is no published release yet. Installation methods and the
verification state of each one are in the
[installation guide](docs/guides/installing.md). Until the first signed
release, build from source on Linux (next section).

## Quickstart (Linux, from source)

On Debian 13 or Ubuntu 24.04 with a desktop session. Use a disposable
machine or container if you prefer not to install build dependencies on
your own system.

```sh
sudo apt-get install build-essential cmake ninja-build pkg-config \
  libwebkit2gtk-4.1-dev libsoup-3.0-dev libssl-dev zlib1g-dev
git clone https://github.com/Obed0101/tureen.git && cd tureen
cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
TUREEN_SELFTEST=1 ./build/tureen-hello   # exits 0 when every check passes

build/tureen create my-app --template vanilla
cd my-app
../build/tureen doctor
../build/tureen dev                      # window with live reload; Ctrl+C stops it
```

Next steps: [run your first app](docs/guides/getting-started.md),
[the CLI reference](docs/guides/cli.md),
[configuration](docs/guides/configuration.md) and
[packaging](docs/guides/packaging.md). Build options are in the
[runtime README](runtime/README.md#build).

## Help wanted

The most useful contribution right now is a test run on hardware this
project does not have. Each task lists the exact commands, the evidence to
collect and where to put it:

- [Windows: WebView2 apps, inspector setting and processes](.github/help-wanted/windows-native.md)
- [macOS: build and run the WKWebView platform layer](.github/help-wanted/macos-native.md)
- [Android: install, pair and reload on a phone over USB and Wi-Fi](.github/help-wanted/android-phone.md)
- [iOS: signed build and install on an iPhone](.github/help-wanted/ios-device.md)
- [Benchmark against Tauri on more machines](.github/help-wanted/benchmark-machines.md)
- [Independent security audit](.github/help-wanted/external-audit.md)

Report results with the **Platform test result** issue form. Reviews of the
specifications and evidence that refutes a claim are just as welcome.

## Why

Frameworks such as Tauri showed that system WebViews give small, efficient
apps. Their remaining costs are mostly on the developer's side: compiling a
native binary for every app, multi-gigabyte build directories, per-platform
toolchains, and device and automation workflows that differ on every
platform. Tureen's hypothesis is that conventional apps do not need any of
that. These are design goals; the status table above says where each one is
measured.

- **No native toolchain for conventional apps.** `tureen build` packages
  your frontend with a prebuilt runtime downloaded once into a global,
  content-addressed store.
- **Small attack surface at runtime.** System WebView, no listening sockets
  in production, capabilities bound to windows and origins, explainable
  permission denials, signed runtimes and updates
  ([security model](specs/security/SECURITY_MODEL.md)).
- **One loop on every device.** Pair a phone once by QR, install a dev build
  once, then see every change on every device at the cheapest update level.
- **Built for agents.** The same operation registry generates the TypeScript
  SDK, the CLI's JSON interface, MCP tools and documentation.

What Tureen keeps from Tauri and where it differs:
[FEATURE_PARITY](specs/product/FEATURE_PARITY.md).

## Documentation

- [Guides](docs/guides/getting-started.md) ·
  [API reference](docs/reference/README.md) ·
  [Runtime](runtime/README.md)
- [Specifications index](specs/README.md)
- [Product](specs/product/PRODUCT.md) · [Architecture](ARCHITECTURE.md) ·
  [Roadmap](ROADMAP.md) · [Implementation plan](specs/IMPLEMENTATION_PLAN.md)
- [Security model](specs/security/SECURITY_MODEL.md) ·
  [Development security](specs/security/DEVELOPMENT_SECURITY.md)
- [Benchmark methodology](specs/BENCHMARK_METHODOLOGY.md)
- [Architecture decisions](specs/decisions/)

## Contributing

See [CONTRIBUTING](CONTRIBUTING.md), [GOVERNANCE](GOVERNANCE.md) and the
[Code of Conduct](CODE_OF_CONDUCT.md). Coding agents should also read
[AGENTS.md](AGENTS.md). Questions and ideas go to GitHub Discussions.

Security issues: please follow [SECURITY.md](SECURITY.md) and do not open
public issues.

## Acknowledgements

Tureen builds on ideas proven by Tauri, Electron, Capacitor, Expo, Wails,
Neutralinojs, Electrobun, Vite and the MCP community. Names are used only to
refer to those projects.

## License

Licensed under either of

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))
- MIT license ([LICENSE-MIT](LICENSE-MIT))

at your option. The artwork in [`assets/brand/`](assets/brand/README.md) is
licensed under CC BY 4.0; use of the name and logo follows the
[trademark summary](specs/BRANDING.md#trademark-policy-summary).

Unless you explicitly state otherwise, any contribution intentionally
submitted for inclusion in the work by you, as defined in the Apache-2.0
license, shall be dual licensed as above, without any additional terms or
conditions.
