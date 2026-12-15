# Runtime Distribution, Caching and Packaging

Status: **Draft**. This is Tureen's primary differentiator: conventional apps
are packaged from prebuilt, verified runtimes, and development never produces
per-project native build outputs.

## Problem statement

In Rust-based frameworks, each project compiles its native dependency graph.
`target/` directories accumulate debug and release artifacts, incremental
caches and debug symbols per project, and the global package registry cache
grows with every dependency version. The distributed app is a few megabytes;
the development footprint can be orders of magnitude larger. Numbers and
sources: [COMPETITIVE_ANALYSIS](../research/COMPETITIVE_ANALYSIS.md#storage).

Tureen's answer is architectural: **the native part is compiled once by the
project's CI, verified, and shared**. The answer is not "move the same bytes
to a global cache": the store has a size budget and garbage collection, and
its contents are small (a runtime is targeted at ~1 MB compressed per target
and profile).

## Artifacts

| Artifact | Content | Typical consumer |
|---|---|---|
| Release runtime | Executable for one target and module profile | `tureen build` |
| Dev runtime | Release runtime + dev bridge | `tureen dev`, Preview |
| Plugin package | Prebuilt plugin binaries per target + manifest | apps using that plugin |
| Platform kit | Small helpers needed for a packaging format (for example an icon converter) | `tureen build --format …` |

Every artifact is described by a manifest:

```jsonc
{
  "name": "runtime",
  "version": "0.3.0",
  "target": "macos-arm64",
  "profile": "standard",
  "flavor": "release",          // or "dev"
  "files": [{ "path": "tureen-runtime", "blake3": "…", "size": 912384 }],
  "modules": ["core", "fs", "dialog", "clipboard", "shell", "notification", "menu"],
  "sbom": "runtime-macos-arm64-standard.cdx.json",
  "provenance": "runtime-macos-arm64-standard.intoto.jsonl"
}
```

## Global store

```text
$TUREEN_HOME (default: OS cache dir / tureen)
├── store/
│   └── b3/<first-2-hex>/<blake3-hash>     ← immutable, read-only blobs
├── index/
│   └── runtime/0.3.0/macos-arm64/standard/release.json   ← manifest → blobs
├── projects.json                            ← registered project roots (GC roots)
└── tmp/                                     ← atomic downloads, cleaned on start
```

- **Content addressed** with BLAKE3. Identical files are stored once,
  regardless of how many versions or projects reference them.
- **Immutable.** Blobs are written to `tmp/`, verified, then atomically renamed.
  A crash never leaves a corrupt blob addressable.
- **Run in place.** `tureen dev` executes the dev runtime directly from the
  store. Nothing is copied into the project.
- **Materialization** (only for `tureen build` outputs) uses, in order:
  reflink/clone (`FICLONE` on Btrfs/XFS, `clonefile` on APFS, block cloning on
  ReFS), then a regular copy. Hard links are not used for outputs because a
  later in-place modification (for example code signing) would corrupt the
  store.
- **Concurrency safe.** Multiple CLI processes share the store using file
  locks on index entries only; blobs need no locks.

## Garbage collection

```sh
tureen cache status     # size by kind, version and target; reclaimable bytes
tureen cache gc         # remove unreferenced entries
tureen cache gc --keep-latest 2 --max-size 1GiB
tureen cache verify     # re-hash all blobs
tureen clean            # project-level: remove .tureen/ caches of this project
```

- Roots: runtimes and plugins referenced by registered projects' lockfiles,
  plus the latest version of each target the user has used.
- Default budget: 1 GiB; GC runs opportunistically after downloads when the
  budget is exceeded, never during a running dev session.
- Projects that no longer exist on disk are pruned from `projects.json`.

## Download and verification

1. Resolve version from the project lockfile (`tureen.lock`) or the CLI's
   default channel.
2. Download the manifest and its detached signature from the release origin
   (GitHub Releases at first; mirrors allowed because trust comes from the
   signature, not the host).
3. Verify the manifest signature with keys pinned in the CLI (Ed25519,
   minisign-compatible format; key rotation via a signed key list).
4. Download only missing blobs, verify each BLAKE3 hash, store.
5. Record the resolved hashes in `tureen.lock` so every machine uses identical
   bytes.

Offline mode (`--offline`) uses the store only and fails clearly when an
artifact is missing. Air-gapped installs import a bundle with
`tureen cache import <file>`.

Later: Sigstore-style transparency logs and GitHub artifact attestations for
provenance, evaluated in Phase 9.

## Build pipeline for conventional apps

```mermaid
flowchart LR
  A["Run frontend build<br/>(npm run build)"] --> B["Collect dist/<br/>hash + compress assets"]
  B --> C["Compile manifest<br/>validate config + capabilities"]
  C --> D["Select runtime<br/>target + profile from store"]
  D --> E["Assemble package<br/>.app / .exe / AppImage …"]
  E --> F["Sign (optional)<br/>platform signer"]
```

No step compiles native code. The frontend build is the developer's existing
toolchain. Target for steps B–E: under 5 seconds for a typical app on a
reference machine (methodology in
[BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md)).

### Asset packing

- Assets are stored in a simple indexed pack: header, sorted index
  (path → offset, size, hash, encoding, content type), data.
- Compression per file: `zstd` or `brotli` for text, stored as-is for already
  compressed formats. The runtime serves pre-compressed bytes when the engine
  accepts the encoding and decompresses otherwise. The codec choice is decided
  by measurement of decoder size vs ratio (E7).
- Deterministic: sorted entries, no timestamps, fixed compression levels →
  identical input gives identical output (reproducible builds).

### Packaging formats

| OS | Format | Can be produced from any host? | Notes |
|---|---|---|---|
| macOS | `.app`, `.zip` | Yes (bundle layout is files) | `tureen build --format app` writes the zipped bundle; must be signed or ad-hoc signed to run on other machines |
| macOS | `.dmg` | macOS host with `hdiutil` | `tureen build --format dmg` writes a UDZO image; creation, mount and checksum **VERIFIED** on macOS 27 arm64, app launch and reproducibility **UNVERIFIED** |
| macOS | Signing + notarization | macOS host, a Developer ID and a notary keychain profile | `--codesign` signs nested targets first and the app last (hardened runtime, timestamp, no `--deep`); `--notarize` submits and staples. The tool contract is **VERIFIED** with a fake signer; real credentials, notarization and Gatekeeper are **UNVERIFIED** |
| Windows | portable `.exe`, `.zip` | Yes | |
| Windows | NSIS installer | Yes, if the NSIS compiler is available | |
| Windows | MSI / MSIX | To be verified from non-Windows hosts | Otherwise performed on a Windows worker |
| Windows | Authenticode signing | Possible from non-Windows hosts with open-source signers (to be verified) | Keys stay on the signing host |
| Linux | `.tar.gz`, AppImage | Yes | WebKitGTK is a system dependency, declared not bundled |
| Linux | `.deb`, `.rpm` | Yes | Dependencies declared per distribution |
| Linux | Flatpak | Needs flatpak-builder | Optional, later |
| Android | `.apk` / `.aab` | Needs Android build tools (downloaded on demand) | Signed with the developer's keystore |
| iOS | `.ipa` | Requires macOS with Xcode for signing and provisioning | Via a macOS worker |

Formats that need vendor tools are delegated to workers
([REMOTE_DEVELOPMENT](../devloop/REMOTE_DEVELOPMENT.md#build-workers)).

## Custom native code

Only when a project contains a native extension:

- Sidecars are the default native mechanism
  ([ADR 0017](../decisions/0017-sidecar-first-native-extensions.md)). The
  first version resolves a local `plugins/<name>/` package, validates
  `tureen-plugin.json` and its ops files, pins the manifest, ops files and
  per-target binaries in `tureen.lock` version 2, and stages the selected
  target binary with the app bundle. Tureen does not compile sidecar code in
  `tureen dev` or `tureen build`; the package author supplies the target
  binaries. Registry plugin packages and downloads are **not implemented**.
- For a future in-process native plugin, the plugin is compiled once per
  target and cached in the global store keyed by the hash of its sources,
  toolchain version and flags. Other projects using the same plugin version
  reuse it.
- A downloaded toolchain would live in the store (`tureen toolchain add`) and
  share the store's GC.
- Build outputs live in the store, not in the project. `tureen clean` and
  `tureen cache gc` reclaim them.

## System dependencies

| Platform | WebView | Shipped by Tureen? |
|---|---|---|
| macOS / iOS | WKWebView | No, part of the OS |
| Windows 10/11 | WebView2 Evergreen | No; normally present on current Windows. Installers can bootstrap it when missing |
| Linux | WebKitGTK | No; declared as a package dependency. Version support matrix in [TARGET_MATRIX](../product/TARGET_MATRIX.md) |
| Android | System WebView | No, updated through the Play Store |

## Supply-chain outputs

Every runtime and plugin release ships with: SBOM (CycloneDX), build
provenance, signature, and the exact toolchain version. Apps built by
`tureen build --sbom` get an SBOM combining the runtime SBOM, plugin SBOMs and
the frontend lockfile.

## Implementation status (Phase 5)

Phase 5 implements the store, signed downloads, the lockfile, GC and
`tureen build` in the C++ CLI on POSIX systems
([`store.cpp`](../../cli/src/store.cpp), [`build.cpp`](../../cli/src/build.cpp),
[results](../../runtime/RESULTS.md#phase-5)). What differs from the design
above:

- **Artifacts.** Only runtimes exist: `tureen-runtime` (release flavor, a
  generic executable that loads `<name>.tpak` next to it) and
  `tureen-dev-runtime` (dev flavor). One profile, `minimal`, with the core
  modules. Plugin packages and platform kits are **not implemented**. The
  manifest has no `sbom` or `provenance` fields yet.
- **Manifest files.** `index/<name>/<version>/<target>/<profile>/<flavor>.json`
  is the signed manifest, byte for byte, with its `.minisig` next to it, so
  `tureen cache verify` can re-check every signature offline.
- **Release origin.** Layout: `v<version>/<name>-<target>-<profile>-<flavor>.json`,
  its `.minisig`, and one file per blob named by its BLAKE3 hash (with `.zst`
  when compressed with zstd). `tureen-release` writes this layout; signing is
  a separate `minisign -S` step. The origin is `--origin`, then
  `TUREEN_RELEASE_ORIGIN`, then a default compiled into the CLI. No default
  is configured until the project publishes releases, so downloads need an
  explicit origin. `https://` URLs and local directories are accepted; plain
  `http://` is refused (`E_INSECURE_ORIGIN`).
- **Signatures.** Ed25519 in the minisign format, verified with OpenSSL:
  prehashed (`ED`, BLAKE2b-512) and legacy (`Ed`) signatures, and the global
  signature over the trusted comment. Public keys are pinned at build time
  (`-DTUREEN_TRUSTED_KEYS`). A CLI built without a key refuses every download
  (`E_NO_TRUSTED_KEY`). **Key rotation through a signed key list is not
  implemented.**
- **Transport.** A minimal HTTPS/1.1 client on OpenSSL: TLS 1.2 or newer,
  the system CA store plus `TUREEN_CA_FILE`, host name verification,
  redirects only to `https://` (at most 6), size limits from the signed
  manifest. Trust still comes from the signature, not from TLS.
- **Locking.** One store-wide `flock` (shared for reads, exclusive for
  writes and GC) instead of per-entry locks. Blobs are written to `tmp/`,
  verified, made read-only and renamed.
- **Materialization.** `FICLONE`, then a copy; every copy is re-hashed, so a
  damaged store blob fails the build with `E_STORE_CORRUPT`. `clonefile` and
  ReFS block cloning are **not implemented** (no macOS or Windows build of
  the store yet).
- **GC.** Roots are the lockfiles of registered projects plus the newest
  `--keep-latest` versions (default 1) per name, target, profile and
  flavor. With `--max-size`, the "latest" roots are dropped oldest first
  until the store fits; locked runtimes are never dropped, and the result
  reports `overBudget` when they alone exceed the budget. After a download
  that exceeds the budget (default 1 GiB, `tureen cache budget`), the same
  GC runs automatically and keeps the release just fetched. The "never
  during a running dev session" rule is met because `tureen dev` keeps the
  runtime it started in `tureen.lock`, which is a GC root.
- **Air-gapped installs.** `tureen cache import <dir>` takes an origin
  directory (signatures are checked as for a download), not a single bundle
  file.
- **Asset pack (`.tpak`).** Header (`TUREENPK`, format 1, entry count,
  `tureen.json` bytes), an index sorted by path (path, encoding, offset,
  stored size, size, BLAKE3), then the data. Each file is compressed with
  zstd level 19 when that makes it smaller; known compressed formats are
  stored. The runtime decompresses an entry on first use; serving
  pre-compressed bytes to the engine is **not implemented**. Content types
  come from the file extension at serve time.
- **`tureen build`.** Runs `frontend.buildCommand` (if any), packs
  `frontend.dist` (default `frontend.root`), takes the release runtime from
  the store (downloading it if needed and recording it in `tureen.lock`),
  stages a private directory under `.tureen/build/`, runs `--sign-command`
  on the staged executable or `.app`, and writes an archive to `release/`.
  On macOS, `--codesign` and `--notarize` replace the generic hook. The
  defaults are `.tar.gz` for Linux, `.zip` for Windows, a zipped `.app` with
  `Info.plist` for macOS. Archives have sorted entries, fixed owners and a
  fixed time (`SOURCE_DATE_EPOCH`, else 0), so the same inputs give the
  same bytes; a DMG is not reproducible because `hdiutil` adds metadata and
  reads no epoch. The staging directory is removed after a successful build.
  The Windows layout is produced on Linux and has not run there
  (**UNVERIFIED**). The macOS bundle staging, the full store-to-app flow with
  a throwaway origin and fake signer tools, and the DMG helpers are covered
  by `test_modules`/local runs on macOS; the release workflow itself is
  **UNVERIFIED** until it runs for a tag.
- **Platforms.** Linux **VERIFIED**. The store and `tureen build` need
  OpenSSL 3 and zlib and are POSIX code; the Windows CLI returns
  `E_UNSUPPORTED` for them. The generic runtime builds for Windows and
  macOS; the CLI builds and packages on macOS with Apple clang.

### Building additional desktop formats

Use `tureen build --target <target> --format <format>`. The runtime still
comes from the signed store. Packaging helpers must already be installed;
the CLI does not download them. The signing hook applies to the payload,
not the finished installer.

| Target | Format | Build requirement and output |
|---|---|---|
| Linux x64/arm64 | `deb` | `dpkg-deb`. Installs a launcher in `/usr/bin` and the runtime, pack and notices in `/usr/lib/<slug>`. Declares the WebKitGTK 4.1 dependency. |
| Linux x64/arm64 | `rpm` | `rpmbuild`. Same layout; targets distributions providing `webkit2gtk4.1`. |
| Linux x64/arm64 | `appimage` | `mksquashfs`, `readelf` and a trusted target-matched [type-2 runtime](https://github.com/AppImage/type2-runtime). Set `TUREEN_APPIMAGE_RUNTIME` to its absolute path. WebKitGTK 4.1 remains a system dependency. |
| Windows | `nsis` | `makensis`. Per-user installer; creates a Start Menu shortcut. |
| Windows x64 | `msi` | Python 3 and [wixl](https://wiki.gnome.org/msitools/). Per-machine installer. Requires a numeric three-part MSI version. |
| macOS arm64/x64 | `dmg` | `hdiutil` on a macOS host. UDZO image of the staged `.app`; `--notarize` submits the image and staples it. |

The AppImage packager uses the supplied runtime unchanged. Set
`TUREEN_APPIMAGE_NOTICES` to the absolute path of its accompanying license
notices; the packager copies them into the image. The publisher must satisfy the
redistribution requirements of the selected runtime. None of these
formats bundles WebKit or WebView2. Byte-for-byte reproducibility of
external installer tools is **UNVERIFIED**.

**VERIFIED** on Linux x64: the `packages` stage of
[Linux CI](../../runtime/ci/linux.sh) extracted all seven Linux and Windows
formats without installing them on the host. Four extracted Linux apps
passed the WebView self-test. The three Windows payloads matched the test
fixture ([results](../../runtime/results/linux/packages.txt)). Native Windows
installation and WebView2 execution are **UNVERIFIED**.

**VERIFIED** on macOS 27 arm64: `test_modules` stages the `.app` layout with
a fake runtime, checks the plist keys, notices and executable bits, signs
Mach-O files and a nested `.app` through a fake signer in deepest-first
order, and creates and mounts a UDZO DMG with `hdiutil`. A full
`tureen build --format app` and `--format dmg` run with a throwaway origin
and fake signer/notary tools (real `hdiutil`) produced the JSON fields, the
zipped `.app`, a verified `.dmg`, and the expected failure codes
([results](../../runtime/results/macos/p7a.txt)). Signing with a real
Developer ID, notarization, stapling against Apple's service and Gatekeeper
acceptance need credentials and are **UNVERIFIED**; the release workflow
produces unsigned `macos-arm64` artifacts unless `MACOS_SIGN_IDENTITY` and
`MACOS_NOTARY_PROFILE` are configured. App Store submission, MSIX, Flatpak
and mobile installer generation are **not implemented** by this command.

## Acceptance criteria (Phase 5)

- Creating 50 projects with the same runtime version adds less than 1 MB of
  native artifacts per project (only `.tureen/` metadata) — measured, not
  estimated.
- `tureen build` for the reference app completes in under 5 s on the reference
  hardware, excluding the frontend build.
- A tampered blob, manifest or signature is rejected with a clear error.
- Two builds from the same inputs produce byte-identical payloads.
- `tureen cache gc` keeps the store under its budget without breaking any
  registered project.
