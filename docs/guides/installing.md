# Install the Tureen CLI

This guide lists the ways to install the `tureen` CLI from a signed
release, and how far each one is tested. No release has been published
yet: the commands below show the layout that the
[release workflow](../../.github/workflows/release.yml) prepares and that
a maintainer publishes after signing ([releasing](releasing.md)).

## What you get

- The `tureen` CLI for Linux x86_64. It links the system OpenSSL 3, zlib,
  GLib, libsoup 3, libsecret and qrcodegen libraries. The release workflow
  builds it on Ubuntu 22.04 and refuses a binary that needs a glibc newer
  than 2.35, the floor of the [target matrix](../../specs/product/TARGET_MATRIX.md).
  The tested Ubuntu 22.04 build needs glibc 2.34
  ([evidence](../../runtime/results/linux/ubuntu-22.04.txt)).
- Release runtimes (`minimal` and `full`) that the CLI downloads into a
  per-user store with `tureen runtime fetch`. The CLI checks each runtime
  manifest against the release key compiled into it.
- A Windows `tureen.exe` from the cross-build. On Windows the runtime store
  and `tureen build` return `E_UNSUPPORTED` (**not implemented**).

A release does not include `tureen-dev-runtime`, so `tureen dev` still
needs a [source build](../../runtime/README.md#build). There is no macOS
build yet.

## Status

**VERIFIED** means the `install` stage of [Linux CI](../../runtime/ci/linux.sh)
ran the method against a candidate signed with a throwaway key and served
from a local HTTP server ([results](../../runtime/results/linux/install.txt)).
**UNVERIFIED** means the files are rendered and checked for syntax only.

| Method | Platform | Status |
|---|---|---|
| [`install.sh`](#shell-script-linux) | Linux x86_64 | **VERIFIED** on Debian 13 with `dash` and `bash` |
| [`npx tureen`](#npm-and-npx) | Linux x86_64 | **VERIFIED** with Node.js 22 and npm 10 |
| [`.deb`](#deb-and-rpm) | Debian, Ubuntu | **VERIFIED**: installed with `apt` on Debian 13 |
| [`.rpm`](#deb-and-rpm) | Fedora | **VERIFIED**: installed with `dnf` in a Fedora 45 container |
| [AUR `tureen-bin`](#arch-linux-aur) | Arch Linux | **VERIFIED**: `makepkg -si` in an Arch Linux container |
| [AUR `tureen`](#arch-linux-aur) (source) | Arch Linux | **VERIFIED**: builds offline from pinned archives against OpenSSL 4.0 in an Arch Linux container ([log](../../runtime/results/linux/install-aur-source.txt)) |
| [Nix flake](#nix) | NixOS, Nix on Linux | **VERIFIED**: built and run in a Nix container |
| [Homebrew](#homebrew) | Linux | **UNVERIFIED**; macOS has no build |
| [`install.ps1`](#windows) | Windows x64 | **UNVERIFIED**: no native Windows run |
| [Scoop](#windows) | Windows x64 | **UNVERIFIED** |
| [winget](#windows) | Windows x64 | **UNVERIFIED** |

The npm package, the Homebrew tap, the Scoop bucket, the winget manifests
and the AUR packages are **not published**. The package names below are
proposals.

## How the downloads are checked

Every method starts from `SHA256SUMS`, which lists the SHA-256 of each
release file and is signed with the release key using
[minisign](https://jedisct1.github.io/minisign/).

- `install.sh`, `install.ps1` and the npm wrapper download `SHA256SUMS`
  and `SHA256SUMS.minisig`, check the signature with the public key pinned
  in the script, check that the file lists `origin/v<version>/`, and check
  the CLI's SHA-256 before installing it. A mirror set with `--base-url`
  cannot change the key. They need the `minisign` program.
- The package manifests (Homebrew, Scoop, winget, AUR, Nix, `.deb` and
  `.rpm`) carry the SHA-256 that `packaging/render.py` read from the signed
  `SHA256SUMS`. The renderer checks that signature first. The package
  manager then checks the hash.
- The CLI checks runtime manifests with its own pinned key, whatever
  installed it.

To check a download by hand:

```sh
minisign -V -P <release public key> -m SHA256SUMS
grep '  assets/tureen$' SHA256SUMS   # compare with: sha256sum tureen
```

## Shell script (Linux)

```sh
curl -fsSLO https://github.com/<owner>/<repo>/releases/download/v<version>/install.sh
sh install.sh --with-runtime
```

It installs `~/.local/bin/tureen` (change it with `--dir` or
`TUREEN_INSTALL_DIR`) and, with `--with-runtime`, fetches the `minimal`
release runtime. It refuses to install when a check fails. To check the
script itself, verify `install.sh.minisig` with the release key before
running it. On macOS it stops with a clear error until a macOS build
exists.

## npm and npx

```sh
npx tureen version
```

The `tureen` npm package holds no binary. On first run it downloads the
CLI for the current platform, checks it as `install.sh` does, and caches
it under `~/.cache/tureen/npm/<version>/` (`TUREEN_NPM_CACHE` overrides
it). It checks the cached file's hash before every run. It needs
`minisign` on PATH. The per-platform optional-dependency packages described
in [developer experience](../../specs/product/DEVELOPER_EXPERIENCE.md#distribution-of-the-cli)
are **not implemented**.

## .deb and .rpm

`packaging/linux/build-packages.sh` builds both from the released files
after checking them against the signed hashes. The `.deb` takes its
dependencies from `dpkg-shlibdeps`; `rpmbuild` derives the `.rpm`
requirements from the binary.

```sh
sudo apt install ./tureen_<version>_amd64.deb
sudo dnf install ./tureen-<version>-1.x86_64.rpm
```

No apt or dnf repository is set up.

## Arch Linux (AUR)

`tureen-bin` installs the released binary. It depends on `openssl-3` and
`qrcodegen-cmake`, the Arch packages that provide `libssl.so.3` and
`libqrcodegen.so.1`. `tureen` builds the CLI from a pinned commit, with the
zstd and BLAKE3 archives pinned in [deps.cmake](../../runtime/cmake/deps.cmake),
so the build downloads nothing else, and pins the release key into the
CLI. The source package builds and runs against the OpenSSL 4.0 that Arch Linux
now ships ([log](../../runtime/results/linux/install-aur-source.txt)).

```sh
git clone https://aur.archlinux.org/tureen-bin.git && cd tureen-bin && makepkg -si
```

## Nix

```sh
nix run github:<owner>/<flake repository> -- version
```

The rendered flake fetches the released binary by hash and patches it
with `autoPatchelfHook`. nixpkgs ships qrcodegen only as a static
library, so the flake builds the shared `libqrcodegen.so.1` from the same
source. It is a prebuilt binary, not a source build. The repository holds
only the template (`packaging/nix/flake.nix.in`), so the rendered flake
must be published separately.

## Homebrew

The formula for a tap is Linux-only (`depends_on :linux`) because no macOS
build exists. **UNVERIFIED**: it has not been run with Homebrew.

```sh
brew install <owner>/tureen/tureen
```

## Windows

**UNVERIFIED.** `tureen.exe` comes from the Linux cross-build and has
only run under Wine ([results](../../runtime/RESULTS.md#windows-ciwindows-crosssh)).
`install.ps1` needs `minisign.exe` on PATH and installs
`%LOCALAPPDATA%\Programs\Tureen\bin\tureen.exe`, adding it to the user
PATH.

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1
scoop bucket add tureen https://github.com/<owner>/scoop-tureen
scoop install tureen
winget install Tureen.Tureen
```

## Uninstall

Remove the binary (`~/.local/bin/tureen`), the npm cache
(`~/.cache/tureen/npm`) or the package with its manager. The runtime store
is separate; see `tureen cache` in the [CLI reference](cli.md#cache).
