# Prepare and sign a release

This guide is for maintainers. It produces a signed release candidate.
Publishing it is a separate, manual decision and is not covered here.

## 1. Keys

Create the release key once, on an offline machine, with a password:

```sh
minisign -G -p tureen-release.pub -s tureen-release.key
```

Keep the secret key offline. Set the repository variable
`RELEASE_PUBLIC_KEY` to the second line of `tureen-release.pub`. It is a
public key, not a secret. The CLI built for a tag pins it through
`-DTUREEN_TRUSTED_KEYS`.

## 2. Build the candidate

Push a protected `v<version>` tag that matches the version in
`runtime/CMakeLists.txt`. The [release workflow](../../.github/workflows/release.yml)
then does the following:

- builds and checks Linux and Windows deliverables;
- rehearses the signing below with a throwaway key
  (`runtime/ci/test_release_candidate.sh`);
- attests the verified deliverables;
- uploads `unsigned-candidate-<sha>`, laid out by `runtime/ci/release_prepare.py`
  and completed with the Windows CLI by `runtime/ci/release_add_windows.py`;
- uploads `packaging-draft-<sha>`: installers and package manifests rendered
  from the unsigned candidate by `packaging/render.py`, marked `DRAFT`.

The candidate contains:

| Path | Content |
|---|---|
| `origin/v<version>/` | Runtime blobs and the `minimal` and `full` release manifests for `linux-x64` |
| `assets/` | Linux CLI, runtimes, reference app archives, SBOMs and notices |
| `assets/windows-x64/` | Windows CLI (`tureen.exe`) from the cross-build and its SBOMs |
| `SHA256SUMS` | SHA-256 of every file above |
| `RELEASE_NOTES.md` | Draft notes taken from `CHANGELOG.md` |
| `TO_SIGN.txt` | Files to sign, one per line |

## 3. Sign offline

Download the candidate artifact, verify its provenance, then copy it to the
offline machine:

```sh
gh attestation verify assets/tureen --repo <owner>/<repo>
sha256sum -c SHA256SUMS
while read -r f; do
  minisign -S -s tureen-release.key -m "$f" -t "tureen <version>"
done < TO_SIGN.txt
```

Each signature lands beside its file as `<file>.minisig`. Check them with
the public key:

```sh
while read -r f; do minisign -V -p tureen-release.pub -m "$f"; done < TO_SIGN.txt
```

## 4. Check before publishing

Import the signed origin with the CLI from the same tag:

```sh
TUREEN_HOME=$(mktemp -d) assets/tureen cache import origin
```

Both profiles must import. A manifest that does not verify returns
`E_SIGNATURE`. Edit `RELEASE_NOTES.md` as needed. Publishing the origin and
the assets is outside this guide and requires a maintainer decision.

The Windows deliverables come from a cross-build and have their own
artifact (`verified-windows`); only the Windows CLI joins the candidate,
and none of them is part of the runtime origin.
No macOS or mobile release artifacts are produced. See
[release checks](../../specs/security/RELEASE_CHECKS.md) for what the
workflow verifies and what it does not.

## 5. Render the installers and package manifests

The draft in `packaging-draft-<sha>` shows what changes, but its hashes are
not yet covered by a signature. After signing, render again from the
signed candidate. The renderer checks `SHA256SUMS.minisig` with the public
key and every listed hash before it writes anything:

```sh
python3 packaging/render.py --candidate <signed candidate> --public-key "$(tail -1 tureen-release.pub)" \
  --base-url https://github.com/<owner>/<repo>/releases/download/v<version> \
  --repo-url https://github.com/<owner>/<repo> --commit <tag commit> \
  --out packaging-out --publish-dir release-assets
for f in packaging-out/install.sh packaging-out/install.ps1; do
  minisign -S -s tureen-release.key -m "$f" -t "tureen <version> installer"
done
packaging-out/linux/build-packages.sh release-assets packages
```

Release assets are flat: `packaging-out/PUBLISH.txt` maps each asset name
to its candidate path. With GitHub Releases, the runtime origin is
`https://github.com/<owner>/<repo>/releases/download`, because the CLI
fetches `<origin>/v<version>/<file>`. Downloads through that origin are
**UNVERIFIED**; the tests serve the same flat layout from a local server.
Set the repository variable `RELEASE_DOWNLOAD_URL` when the assets live
elsewhere.

## 6. Publish (maintainer decision)

Nothing below is automated. Each channel needs its account or repository
first. [Installing](installing.md) records which methods are tested.

| Channel | What to publish | Where |
|---|---|---|
| Release assets | `release-assets/*`, `install.sh`, `install.ps1` and their `.minisig`, the `.deb` and `.rpm` from `packages/` | GitHub release for tag `v<version>` |
| npm | `npm publish packaging-out/npm` (check that the name `tureen` is available) | npm registry |
| Homebrew | `packaging-out/homebrew/Formula/tureen.rb` | tap repository `<owner>/homebrew-tureen` |
| Scoop | `packaging-out/scoop/tureen.json` | bucket repository, `bucket/tureen.json` |
| winget | the three files in `packaging-out/winget/` | pull request to `microsoft/winget-pkgs` under `manifests/t/Tureen/Tureen/<version>/` |
| AUR | `PKGBUILD` and `.SRCINFO` (`makepkg --printsrcinfo > .SRCINFO`) for `tureen-bin` and `tureen` | the AUR repository of each package ([submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines)) |
| Nix | `packaging-out/nix/flake.nix` with its `flake.lock` | a flake repository, or a nixpkgs pull request |
