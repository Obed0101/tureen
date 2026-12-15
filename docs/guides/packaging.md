# Package an app

On Linux, use a distribution-enabled Linux CLI with the public key for your
signed runtime origin pinned at build time. You need a release runtime matching
the version, target and profile; the dev binary is not a substitute.
From the project root, set `TUREEN_RELEASE_ORIGIN` to your signed origin
directory or HTTPS URL, then run:

```sh
tureen runtime fetch --flavor release --target linux-x64 --profile minimal
tureen build --offline --target linux-x64 --profile minimal
```

Use `minimal` for core operations, `standard` for the standard modules
and `full` when optional modules are needed. Fetch and build the same
profile. Keep `tureen.lock` with the project so later builds can use the
locked runtime. Offline mode requires the verified runtime in the store;
it does not restrict network access by your frontend build command.

The CLI runs `frontend.buildCommand` if configured (use `--skip-frontend`
only if assets are ready), packs `frontend.dist` or `frontend.root`, then
places the pack next to the release executable. The default output directory
is `release/`. Extract the Linux archive and launch the executable
alongside its matching `.tpak`.

The Linux output is a tar.gz; Windows produces a zip. Native execution of
those layouts is **UNVERIFIED** in the [packaging results](../../runtime/RESULTS.md#phase-5).
Signing the runtime manifest is distinct from OS package signing.
Maintainers producing the signed runtime origin follow
[releasing](releasing.md).

Projects with `plugins` in `tureen.json` also need a valid `tureen.lock`
version 2 written by `tureen plugin lock`. `tureen build` resolves and
verifies each package against the lock, embeds the canonical plugin
registry in the `.tpak` payload (format 2), and stages the target sidecar
binaries under `sidecars/<plugin>/` next to the runtime executable
(`Contents/MacOS` in a macOS bundle) with mode `0755`. Staged sizes and
BLAKE3 hashes are checked again before archiving; a missing or changed
binary fails with `E_CONFIG` or `E_LOCK_MISMATCH`. `--sign-command` runs
for the main executable and each staged sidecar (`$TUREEN_SIGN_PLUGIN`
names the plugin), and macOS `--codesign` covers staged sidecars because it
signs every Mach-O file in the bundle. See
[native extensions](native-extensions.md#packaging-and-signing).

## macOS app and DMG

On macOS, `tureen build --format app` (the default) produces a zipped `.app`
and `tureen build --format dmg` produces a compressed UDZO disk image with
`hdiutil create -volname <name> -srcfolder <app> -ov -format UDZO`. DMG
creation needs a macOS build host; elsewhere `--format dmg` returns
`E_UNSUPPORTED`. `--json` reports the final `format` (`app` or `dmg`), the
`artifact` path, `bytes` and `blake3`.

Both formats stage the same layout:

- `Contents/MacOS` holds the runtime and every `bundle.externalBin` entry.
- `Contents/Resources` holds the asset pack, the `.icns`, the declared
  resources and `THIRD_PARTY_NOTICES.txt`.
- `Contents/Info.plist` carries the bundle identifier, display name, version,
  icon, minimum system version, category and copyright.

The `.dmg` is not bit-for-bit reproducible: `hdiutil` does not take
`SOURCE_DATE_EPOCH` and writes its own metadata. The zipped `.app` uses the
same deterministic archive code as the other formats; signed bytes still
depend on `codesign` and its timestamp.

### Code signing

`--codesign <identity>` signs the staged `.app` before it is zipped or put in
the DMG. It signs every Mach-O file and every nested `.app`/`.xpc` bundle
inside the app, deepest first (`Contents/MacOS`, `Contents/Frameworks`,
frameworks, dylibs, helpers), then the app bundle itself. Every invocation uses
`codesign --force --options runtime --timestamp --sign <identity>`, which
enables the hardened runtime. `--deep` is never used. Any failure returns
`E_SIGN_FAILED` and no artifact is written; a partly signed staging directory
is removed.

`--sign-command <cmd>` remains the generic post-stage hook for Linux, Windows
and worker builds. It is mutually exclusive with `--codesign`.

### Notarization

`--notarize <keychain-profile>` needs `--codesign <identity>` and a profile
created with `xcrun notarytool store-credentials`. It supports `app` and `dmg`
only:

- `app`: the CLI zips the signed `.app`, submits that zip with `xcrun
  notarytool submit --wait --keychain-profile <profile>`, staples the staged
  `.app` with `xcrun stapler staple`, validates the ticket, then rebuilds the
  zip. The shipped zip therefore contains the stapled app.
- `dmg`: the CLI creates the DMG, submits it, then staples and validates the
  DMG itself.

A missing `xcrun`, a missing or invalid credential, a rejected submission or
a failed staple returns `E_UNSUPPORTED` or `E_SIGN_FAILED`; the CLI never
reports success without `status: Accepted` and a validated ticket.

**Evidence.** `--format dmg` creation, the nested-binary signing order with a
fake signer, the plist/layout checks and the notarization tool contract are
**VERIFIED** on macOS 27 arm64 by `test_modules`. A full `tureen build
--format app`/`dmg` run with a throwaway origin and fake `codesign`/`xcrun`
tools (real `hdiutil`) produced the app zip and a verified DMG, and returned
`E_SIGN_FAILED` for a failing signer, a failing notarytool and a missing
`status: Accepted`. Signing with a real Developer ID, submission to Apple's
notary service and Gatekeeper acceptance are **UNVERIFIED**: this machine
has no code-signing identity (`security find-identity -v -p codesigning`
returns 0), and `codesign --timestamp` additionally needs network access to
Apple. A Developer ID Application certificate and a notary keychain profile
are required for that evidence; an unsigned build is not expected to pass
Gatekeeper.

## Bundle executables and resources

Declare files that travel with the app in `tureen.json`:

```json
"bundle": {
  "externalBin": ["bin/ffmpeg", "bin/ffprobe"],
  "resources": ["assets", "licenses/third-party.txt"],
  "icon": "icons/icon.icns",
  "copyright": "Copyright 2026 Example",
  "macos": { "minimumSystemVersion": "13.0", "category": "public.app-category.video" }
}
```

`externalBin` lists executable files. `tureen build` copies each next to the
staged executable, which is `Contents/MacOS` inside a macOS app, and sets mode
`0755`. `resources` lists files or directories; they keep their
project-relative path under `Contents/Resources` on macOS and under the app
root on Linux and Windows. On macOS the build also copies `icon` into
`Contents/Resources` and writes `CFBundleIconFile`, `CFBundleDisplayName`,
`LSMinimumSystemVersion` (default `11.0`), `LSApplicationCategoryType` and
`NSHumanReadableCopyright` into `Info.plist`.

Every path is relative to the project, cannot contain `..`, and must exist
when you build. The build fails with `E_BUNDLE` for a missing path or a
symbolic link that leaves the project. `tureen doctor` reports missing paths
and external binaries without the executable bit (except on Windows, which has
no mode bits). `tureen build --json` reports the staged entries under
`bundle`.

At runtime, `path.executableDir` and the `$EXEDIR` scope variable name the
executable's directory. `$RESOURCE` and `path.resourceDir` name the resource
directory: `Contents/Resources` inside a macOS app bundle, the executable's
directory elsewhere.
