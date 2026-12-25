# Ship updates

This guide takes an app from its first release to a signed update that
installed copies download, verify and start. It uses the
[`updater` module](modules.md#updater) and `tureen publish`.

## How an update works

1. The installed app calls `updater.check`. The runtime downloads the
   update manifest from `modules.updater.endpoint` and its signature from
   `<endpoint>.minisig`, and verifies the signature with
   `modules.updater.pubkeys` ([minisign](https://jedisct1.github.io/minisign/)).
2. `updater.install` downloads every file in the manifest, checks its size
   and BLAKE3 hash, and writes the new version to a second slot next to
   the running one. It refuses an older or equal version.
3. The next start runs the new version as a trial. When its first page
   from `tureen://app` loads with a 2xx status, the new version becomes
   current. When the page does not load within 30 seconds, or the trial
   exits first, the app starts the previous version and keeps it.

An update replaces the files of the package: the executable, the asset
pack (`.tpak`) and the notices; on macOS also `Info.plist` and the files
in `Contents/Resources`. The executable name (the app's slug) must stay
the same from one version to the next.

## Platform status

| Platform | Status |
|---|---|
| Linux x64 | **VERIFIED** on the Linux builder: install, trial, commit and rollback with a packaged runtime ([results](../../runtime/RESULTS.md#phase-9)) |
| Windows x64 | **VERIFIED** on a hosted Windows Server 2022 runner, not on real hardware ([results](../../runtime/RESULTS.md#updater-on-windows-and-macos)) |
| macOS arm64 | **VERIFIED** on a hosted macOS 15 runner, not on a Mac of ours. Writing the slots into `Contents/MacOS` breaks the code signature of a signed bundle; how Gatekeeper treats that is **UNVERIFIED** |

Released runtimes: the release origin carries `linux-x64` runtimes only
(`minimal` and `full`). The updater needs a `standard` or `full` runtime
built with OpenSSL, so on Windows and macOS you need a runtime that you
build and sign yourself (see [Runtimes for Windows and macOS](#runtimes-for-windows-and-macos)).
Official Windows and macOS runtimes with the updater are
**not implemented** in the release pipeline.

## 1. Create a signing key

Install [minisign](https://jedisct1.github.io/minisign/) and create a key
pair. Keep the secret key offline and backed up: installed apps trust only
the public keys they shipped with.

```sh
minisign -G -p updates.pub -s updates.key
```

`updates.pub` has two lines; the second line (`RW...`) is the public key.

Use minisign 0.12 or earlier. minisign 2.0 creates keys and signatures
(`.minisig2`) in a new format that Tureen does not verify (**not
implemented**); `tureen publish` stops with `E_SIGN_FAILED` when it sees
one. Some package managers (Homebrew, for example) already install 2.0;
the [0.12 release](https://github.com/jedisct1/minisign/releases/tag/0.12)
has binaries for Linux, macOS and Windows.

## 2. Configure the app

Add the updater to `tureen.json`, grant its permissions to the window that
checks for updates, and pick a runtime profile that includes it:

```jsonc
{
  "app": { "id": "com.example.notes", "name": "Notes", "version": "1.0.0" },
  "frontend": { "root": "web" },
  "windows": [{ "label": "main", "url": "/index.html" }],
  "capabilities": [{
    "id": "main",
    "windows": ["main"],
    "permissions": ["updater:check", "updater:install"]
  }],
  "modules": {
    "updater": {
      "endpoint": "https://updates.example.com/notes/{target}.json",
      "pubkeys": ["RW..."]
    }
  }
}
```

`{target}` becomes `linux-x64`, `windows-x64`, `macos-arm64` and so on,
so one configuration serves every platform. The endpoint must use
`https` (plain `http` is accepted only on `127.0.0.1` or `localhost`, for
tests). Up to 8 public keys are accepted; list a second key before you
rotate to it.

Check for updates from the page:

```ts
import { updater } from "@tureen/api";

const u = await updater.check();
if (u.available && confirm(`Install ${u.version}?`)) {
  const off = updater.onProgress(({ manifestId, verifiedBytes, totalBytes }) => {
    if (manifestId === u.manifestId) console.log(`${verifiedBytes}/${totalBytes} bytes verified`);
  });
  try {
    const r = await updater.installChecked({ manifestId: u.manifestId });
    if (r.restartRequired) alert(`Restart Notes to use ${r.version}.`);
  } finally {
    off();
  }
}
```

`installChecked` verifies the signature again and rejects a changed manifest
before fetching payloads, even if the version string is unchanged. Check again
and ask for approval again in that case. `install()` still installs the latest
eligible signed update without pinning a previous check. Progress counts whole
verified files, not network chunks. Only a successful response means the trial
slot was published. Neither call restarts the app automatically.

For a port using the Tauri updater shim, call `check()` and then
`update.downloadAndInstall(onEvent)`. The shim reports `Started`, `Progress`
and `Finished`. Tureen does not support downloading separately from staging;
`download()` rejects rather than reporting a fictitious successful download.

## 3. Build and ship the first version

```sh
tureen build --profile full
```

Ship `release/notes-1.0.0-linux-x64.tar.gz` (or the zip on Windows and
macOS) as usual. Users who install it can update from now on.

## 4. Publish an update

Raise `app.version` to `1.1.0`, build again, and publish the artifact:

```sh
tureen build --profile full
tureen publish release/notes-1.1.0-linux-x64.tar.gz --key updates.key \
  --notes "Faster search" --out site/notes
```

`tureen publish`:

- reads the package files and the app's `tureen.json` from the asset pack;
- writes each file to `<out>/<target>/<version>/`;
- writes the manifest `<out>/<target>.json` (the last part of the
  endpoint) with the size, BLAKE3 hash and relative URL of every file;
- runs `minisign -S` to sign it (minisign asks for the key's password) and
  checks the signature with the public keys in the build. A key that the
  app does not trust fails with `E_VERIFICATION`.

The output for the example above:

```text
site/notes/
  linux-x64.json
  linux-x64.json.minisig
  linux-x64/1.1.0/notes
  linux-x64/1.1.0/notes.tpak
  linux-x64/1.1.0/THIRD_PARTY_NOTICES.txt
```

Publish each platform's artifact into the same `--out` directory.
`--json` prints the same facts for scripts and agents. `--no-sign` writes
the manifest only, for a signing step on another machine:

```sh
minisign -S -s updates.key -m site/notes/linux-x64.json
```

Sign after the last change: any change to the manifest after signing
makes installed apps refuse it with `E_SIGNATURE`.

## 5. Upload

Upload the contents of `site/notes/` so that the endpoint URL serves
`linux-x64.json`, for example to `https://updates.example.com/notes/`.
Any static file host works: the updater only sends `GET` requests. Upload
the version directories first and the manifest and its signature last, so
that a client never sees a manifest whose files are missing. File URLs in
the manifest are relative to the manifest, so they stay on the endpoint's
origin.

## 6. Check it

Start the installed 1.0.0 and run the check from the page. After
`updater.install`, quit and start the app again: it runs 1.1.0 as a trial
and keeps it once its first page loads.

To roll back a bad release, publish a new, higher version: the updater
never installs a version older than the running one. A version whose
first page does not load is rolled back on each start, but the updater
does not remember it: it installs it again on the next check until a
higher version is published.

## Runtimes for Windows and macOS

Until the release pipeline ships them, build the runtime from source with
OpenSSL and a `full` profile, and lay it out in a runtime origin that a
CLI built with your key trusts. CI does this in
[`runtime/ci/update_e2e.py`](../../runtime/ci/update_e2e.py) and the
`windows` and `macos` jobs of the
[runtime workflow](../../.github/workflows/runtime.yml):

```sh
cmake -S runtime -B build-upd -DCMAKE_BUILD_TYPE=Release \
  -DTUREEN_RUNTIME_PROFILE=full -DTUREEN_TRUSTED_KEYS="$(sed -n 2p runtime.pub)" \
  -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"   # macOS
cmake --build build-upd --target tureen tureen-release tureen-runtime
```

On Windows the build needs OpenSSL and zlib from vcpkg and
`-DTUREEN_WIN_STORE=ON`. This path is for testing; a runtime you build
yourself is not covered by the project's release checks.

## Limits

- The package must be flat: no subdirectories next to the executable (on
  macOS, none in `Contents/Resources`), at most 64 files of 512 MiB each.
- The executable name must not change between versions.
- Code signing of the update files (Authenticode, Apple notarization) is
  not done by `tureen publish`; sign them with `tureen build --sign-command`
  before you publish. On macOS the update slots still break the outer
  bundle's seal (**UNVERIFIED** with Gatekeeper).
- Delta updates, background download and an update channel per user are
  **not implemented**.
