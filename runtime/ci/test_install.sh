#!/usr/bin/env bash
# Test the CLI installers and package recipes in packaging/ against a release
# candidate signed with a throwaway key. Needs the supply stage outputs in
# WORK: the rehearsed candidate, its throwaway key and the CLI that trusts it.
# Nothing here publishes anything; the files are served from 127.0.0.1.
#   INSTALL_CONTAINERS=1  also test tureen-bin on Arch Linux and the .rpm on Fedora (podman)
#   INSTALL_SOURCE=1      also build the AUR source package in the Arch container
#   INSTALL_NIX=1         also build the Nix flake in a Nix container
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=${WORK:?missing verified build directory}
res=${RES:?missing result directory}
key="$work/rehearsal-key"
[[ -f $work/candidate/SHA256SUMS && -f $key/sec && -x $work/rehearsal-cli/tureen ]] ||
  { echo "run the supply stage first" >&2; exit 1; }
T="$work/install-test"
rm -rf "$T"
mkdir -p "$T"
log="$res/install.txt"
: >"$log"
server=
cleanup() { [[ -z $server ]] || kill "$server" 2>/dev/null || true; }
trap cleanup EXIT
scrub() { sed "s|$work/|<work>/|g; s|127\.0\.0\.1:[0-9]*|127.0.0.1:<port>|g"; }
ok() { echo "  ok   $*" | scrub | tee -a "$log"; }
note() { echo "  --   $*" | scrub | tee -a "$log"; }
section() { echo "== $*" | tee -a "$log"; }
fails() { # fails <pattern> <command...>: the command must fail and print the pattern
  local out rc=0
  out=$("${@:2}" 2>&1) || rc=$?
  if (( rc == 0 )) || ! grep -q -- "$1" <<<"$out"; then
    echo "expected a failure with '$1', got exit $rc:" >&2
    echo "$out" >&2
    exit 1
  fi
}

if [[ ${SKIP_DEPS:-0} != 1 ]]; then
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    minisign curl dpkg-dev rpm rpm2cpio cpio nodejs npm python3-yaml ruby git >/dev/null
  if [[ ${INSTALL_CONTAINERS:-0} == 1 || ${INSTALL_NIX:-0} == 1 ]]; then
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends podman >/dev/null
  fi
fi

section "candidate signed with a throwaway key"
# The CLI in an untagged candidate pins no key, so swap in the rehearsal CLI,
# which pins the throwaway key as a tagged build pins the release key.
cand="$T/candidate"
cp -r "$work/candidate" "$cand"
rm -f "$cand/SHA256SUMS.minisig"
strip -o "$cand/assets/tureen" "$work/rehearsal-cli/tureen"
python3 - "$cand" <<'PY'
import hashlib, sys
from pathlib import Path
c = Path(sys.argv[1])
lines = []
for line in (c / "SHA256SUMS").read_text().splitlines():
    digest, rel = line.split("  ", 1)
    if rel == "assets/tureen":
        digest = hashlib.sha256((c / rel).read_bytes()).hexdigest()
    lines.append(f"{digest}  {rel}\n")
(c / "SHA256SUMS").write_text("".join(lines))
PY
# Windows: a placeholder that only exercises rendering of the Windows manifests.
mkdir -p "$T/windows"
printf 'MZ placeholder, not a Windows build\n' >"$T/windows/tureen.exe"
python3 "$here/release_add_windows.py" --candidate "$cand" --windows "$T/windows" >/dev/null
(cd "$cand" && sha256sum --quiet -c SHA256SUMS)
fails "already has Windows assets" python3 "$here/release_add_windows.py" --candidate "$cand" --windows "$T/windows"
ok "release_add_windows.py adds assets/windows-x64/tureen.exe and SHA256SUMS still checks"
minisign -S -s "$key/sec" -m "$cand/SHA256SUMS" -t "tureen install test" >/dev/null
fails "already signed" python3 "$here/release_add_windows.py" --candidate "$cand" --windows "$T/windows"
ok "release_add_windows.py refuses a signed SHA256SUMS"
pub=$(tail -1 "$key/pub")
version=$(sed -n 's|.*  origin/v\([^/]*\)/.*|\1|p' "$cand/SHA256SUMS" | head -1)
echo "version: $version" | tee -a "$log"
"$cand/assets/tureen" version --json | grep -q "\"version\":\"$version\""

section "render"
port=$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
base="http://127.0.0.1:$port/v$version"
# The AUR source package builds from a git repository at a fixed commit.
src="$T/src.git"
mkdir -p "$src"
tar -C "$root" --exclude=./.git --exclude='./install-results' -cf - . | tar -C "$src" -xf -
git -C "$src" init -q
git -C "$src" add -A
git -C "$src" -c user.name=ci -c user.email=ci@example.com commit -q -m source
commit=$(git -C "$src" rev-parse HEAD)
render=(python3 "$root/packaging/render.py" --candidate "$cand" --public-key "$pub" --base-url "$base"
        --repo-url https://example.com/tureen --commit "$commit" --source-git "file://$src")
"${render[@]}" --out "$T/pkg" --publish-dir "$T/pub/v$version" | tee "$T/render.json" | scrub >>"$log"
[[ ! -e $T/pkg/DRAFT ]]
if grep -rEn '@[A-Z0-9_]+@' "$T/pkg"; then exit 1; fi
ok "every template rendered, no placeholder left"
python3 - "$T/render.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
assert r["signed"] and r["targets"] == ["linux-x64", "source", "windows-x64"], r
assert not r["skipped"], r
PY
cp -r "$work/candidate" "$T/draft-candidate"
rm -f "$T/draft-candidate/SHA256SUMS.minisig"
fails "SHA256SUMS.minisig is missing" python3 "$root/packaging/render.py" --candidate "$T/draft-candidate" \
  --public-key "$pub" --base-url "$base" --out "$T/pkg-unsigned"
ok "an unsigned candidate is refused without --allow-unsigned"
python3 "$root/packaging/render.py" --candidate "$T/draft-candidate" --public-key "$pub" --base-url "$base" \
  --out "$T/pkg-draft" --allow-unsigned >"$T/draft.json"
grep -q '"signed": false' "$T/draft.json" && [[ -f $T/pkg-draft/DRAFT && ! -e $T/pkg-draft/scoop ]]
ok "--allow-unsigned renders a marked DRAFT and skips Windows manifests without a Windows CLI"
minisign -G -W -f -p "$T/other.pub" -s "$T/other.sec" >/dev/null
fails "does not verify with the given public key" "${render[@]}" --public-key "$(tail -1 "$T/other.pub")" --out "$T/pkg-other"
ok "a candidate signed by another key is refused"

section "static checks of the rendered files"
sh -n "$T/pkg/install.sh"
bash -n "$T/pkg/aur/tureen-bin/PKGBUILD" "$T/pkg/aur/tureen/PKGBUILD" "$T/pkg/linux/build-packages.sh"
node --check "$T/pkg/npm/bin/tureen.js"
ruby -c "$T/pkg/homebrew/Formula/tureen.rb" >/dev/null
python3 - "$T/pkg" "$version" <<'PY'
import json, sys, yaml
from pathlib import Path
pkg, version = Path(sys.argv[1]), sys.argv[2]
scoop = json.loads((pkg / "scoop/tureen.json").read_text())
assert scoop["version"] == version and len(scoop["architecture"]["64bit"]["hash"]) == 64
for name in ("package.json", "release.json"):
    assert json.loads((pkg / "npm" / name).read_text())["version"] == version
docs = {p.name: yaml.safe_load(p.read_text()) for p in (pkg / "winget").glob("*.yaml")}
assert {d["ManifestType"] for d in docs.values()} == {"version", "installer", "defaultLocale"}
assert all(d["PackageVersion"] == version and d["PackageIdentifier"] == "Tureen.Tureen" for d in docs.values())
PY
ok "shell, PKGBUILD, Node and Ruby syntax; Scoop, npm and winget manifests parse"
note "install.ps1, the Scoop and winget manifests and the Homebrew formula are not run on Linux"

# Serve the flat release assets as a GitHub release would.
python3 -m http.server --bind 127.0.0.1 --directory "$T/pub" "$port" >"$T/http.log" 2>&1 &
server=$!
for _ in $(seq 50); do curl -fsS -o /dev/null "$base/SHA256SUMS" 2>/dev/null && break; sleep 0.2; done
# A mirror with one changed byte in the CLI.
cp -r "$T/pub" "$T/bad"
printf '\0' >>"$T/bad/v$version/tureen"
# A SHA256SUMS of another version, signed by the right key.
cp -r "$T/pub" "$T/old"
sed -i "s|  origin/v$version/|  origin/v0.0.1/|" "$T/old/v$version/SHA256SUMS"
minisign -S -s "$key/sec" -m "$T/old/v$version/SHA256SUMS" -t "other version" >/dev/null

section "install.sh"
h="$T/user"
mkdir -p "$h"
HOME="$h" TUREEN_HOME="$h/store" dash "$T/pkg/install.sh" --with-runtime --runtime-origin "$T/pub" \
  2>&1 | scrub | tee -a "$log"
"$h/.local/bin/tureen" version --json | grep -q "\"version\":\"$version\""
TUREEN_HOME="$h/store" "$h/.local/bin/tureen" runtime list --json >"$T/runtimes.json"
python3 - "$T/runtimes.json" "$version" <<'PY'
import json, sys
def walk(v):
    if isinstance(v, dict):
        yield v
        for x in v.values(): yield from walk(x)
    elif isinstance(v, list):
        for x in v: yield from walk(x)
found = [d for d in walk(json.load(open(sys.argv[1])))
         if d.get("profile") == "minimal" and d.get("flavor") == "release" and d.get("version") == sys.argv[2]]
assert found, open(sys.argv[1]).read()
PY
ok "dash: installs ~/.local/bin/tureen over HTTP and fetches the minimal release runtime with it"
HOME="$h" bash "$T/pkg/install.sh" --dir "$T/bin2" >/dev/null 2>&1
cmp -s "$T/bin2/tureen" "$cand/assets/tureen"
ok "bash: --dir installs the same verified bytes"
for case in "bad:does not match the signed SHA256SUMS" "old:is not for version"; do
  dir=${case%%:*}
  fails "${case#*:}" env HOME="$h" TUREEN_INSTALL_DIR="$T/no-$dir" sh "$T/pkg/install.sh" \
    --base-url "file://$T/$dir/v$version"
  [[ ! -e $T/no-$dir ]]
  ok "$dir mirror refused before anything is installed: ${case#*:}"
done
cp -r "$T/pub" "$T/forged"
minisign -S -s "$T/other.sec" -m "$T/forged/v$version/SHA256SUMS" -t forged >/dev/null
fails "not signed by the pinned release key" env HOME="$h" TUREEN_INSTALL_DIR="$T/no-forged" \
  TUREEN_INSTALL_BASE_URL="file://$T/forged/v$version" sh "$T/pkg/install.sh"
[[ ! -e $T/no-forged ]]
ok "SHA256SUMS signed by another key refused, also through TUREEN_INSTALL_BASE_URL"

section "npm wrapper"
echo "node: $(node --version), npm: $(npm --version)" | tee -a "$log"
(cd "$T/pkg/npm" && npm pack --silent --pack-destination "$T" >/dev/null)
tgz=$(ls "$T"/tureen-*.tgz)
tar -tzf "$tgz" | sort | tr '\n' ' ' | sed 's/^/files: /' | tee -a "$log"; echo | tee -a "$log"
export npm_config_cache="$T/npm-cache" npm_config_update_notifier=false
TUREEN_NPM_CACHE="$T/npx" npm exec --yes --package="$tgz" -- tureen version --json >"$T/npx.json"
grep -q "\"version\":\"$version\"" "$T/npx.json"
cmp -s "$T/npx/$version/tureen" "$cand/assets/tureen"
ok "npm exec (npx) downloads, verifies and runs the CLI"
TUREEN_NPM_CACHE="$T/npx" npm exec --yes --package="$tgz" -- tureen version >/dev/null
printf '\0' >>"$T/npx/$version/tureen"
fails "changed after it was verified" env TUREEN_NPM_CACHE="$T/npx" npm exec --yes --package="$tgz" -- tureen version
ok "a cached binary changed after verification is not run"
fails "does not match the signed SHA256SUMS" env TUREEN_NPM_CACHE="$T/npx-bad" \
  TUREEN_INSTALL_BASE_URL="file://$T/bad/v$version" npm exec --yes --package="$tgz" -- tureen version
fails "not signed by the pinned release key" env TUREEN_NPM_CACHE="$T/npx-forged" \
  TUREEN_INSTALL_BASE_URL="file://$T/forged/v$version" npm exec --yes --package="$tgz" -- tureen version
fails "is not for version" env TUREEN_NPM_CACHE="$T/npx-old" \
  TUREEN_INSTALL_BASE_URL="file://$T/old/v$version" npm exec --yes --package="$tgz" -- tureen version
[[ ! -e $T/npx-bad/$version/tureen && ! -e $T/npx-forged/$version/tureen && ! -e $T/npx-old/$version/tureen ]]
ok "changed CLI, foreign key and other version refused; nothing cached"

section ".deb and .rpm"
fails "does not match" bash "$T/pkg/linux/build-packages.sh" "$T/bad/v$version" "$T/no-pkgs"
ok "build-packages.sh refuses a CLI that does not match SHA256SUMS"
bash "$T/pkg/linux/build-packages.sh" "$T/pub/v$version" "$T/pkgs" | scrub | tee -a "$log"
deb=$(ls "$T"/pkgs/*.deb)
rpm=$(ls "$T"/pkgs/*.rpm)
dpkg-deb -f "$deb" Version Depends | tee -a "$log"
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq "$deb" >/dev/null
/usr/bin/tureen version --json | grep -q "\"version\":\"$version\""
dpkg -L tureen | grep -qx /usr/bin/tureen
sudo DEBIAN_FRONTEND=noninteractive apt-get remove -y -qq tureen >/dev/null
[[ ! -e /usr/bin/tureen ]]
ok ".deb installs with apt on $(. /etc/os-release && echo "$PRETTY_NAME"), runs and removes cleanly"
rpm -qp --qf '%{NAME} %{VERSION}-%{RELEASE} %{ARCH}\n' "$rpm" 2>/dev/null | tee -a "$log"
rpm -qpR "$rpm" 2>/dev/null | grep -v '^rpmlib(' | sort | tr '\n' ' ' | sed 's/^/requires: /' | tee -a "$log"
echo | tee -a "$log"
mkdir -p "$T/rpm-x"
(cd "$T/rpm-x" && rpm2cpio "$rpm" | cpio -idm --quiet)
cmp -s "$T/rpm-x/usr/bin/tureen" "$cand/assets/tureen"
ok ".rpm payload holds the verified CLI (extracted, not installed on this host)"

section "Arch Linux and Fedora containers"
pm=(sudo podman)
if [[ ${INSTALL_CONTAINERS:-0} != 1 ]]; then
  note "not run (INSTALL_CONTAINERS=1)"
else
  "${pm[@]}" --version | tee -a "$log"
  mkdir -p "$T/out-arch"
  "${pm[@]}" run --rm --network host -v "$T/pkg/aur:/aur:ro" -v "$T/out-arch:/out" \
    -e SOURCE="${INSTALL_SOURCE:-0}" -v "$src:$src:ro" docker.io/library/archlinux:base bash -euc '
    pacman -Syu --noconfirm --needed base-devel sudo git >/dev/null 2>&1
    useradd -m -d /build builder
    echo "builder ALL=(ALL) NOPASSWD: ALL" >/etc/sudoers.d/builder
    cp -r /aur /build/aur
    chown -R builder /build/aur
    su builder -c "git config --global --add safe.directory \"*\""
    cd /build/aur/tureen-bin
    su builder -c "makepkg --printsrcinfo" >/out/tureen-bin.SRCINFO
    su builder -c "makepkg -si --noconfirm" >/out/tureen-bin.log 2>&1 || { tail -40 /out/tureen-bin.log; exit 1; }
    pacman -Q tureen-bin
    for lib in $(ldd /usr/bin/tureen | awk "/=> \\//{print \$3}" | grep -E "libssl|libcrypto|libqrcodegen|libsoup|libsecret"); do
      echo "$lib: $(pacman -Qoq "$lib" || echo not owned)"
    done
    if ldd /usr/bin/tureen | grep "not found"; then exit 1; fi
    tureen version --json
    if [ "$SOURCE" = 1 ]; then
      pacman -Rns --noconfirm tureen-bin >/dev/null
      cd /build/aur/tureen
      su builder -c "makepkg --printsrcinfo" >/out/tureen.SRCINFO
      su builder -c "makepkg -si --noconfirm" >/out/tureen.log 2>&1 || { tail -60 /out/tureen.log; exit 1; }
      pacman -Q tureen
      tureen version --json
    fi
  ' 2>&1 | scrub | tee -a "$log"
  [[ ${PIPESTATUS[0]} == 0 ]]
  ok "Arch Linux: makepkg -si of tureen-bin downloads over HTTP, checks sha256sums, installs and runs"
  [[ ${INSTALL_SOURCE:-0} != 1 ]] || ok "Arch Linux: the source PKGBUILD builds the CLI offline from the pinned archives and runs"
  "${pm[@]}" run --rm --network host -v "$T/pkgs:/pkgs:ro" docker.io/library/fedora:latest bash -euc '
    grep PRETTY_NAME /etc/os-release
    dnf install -y -q /pkgs/*.rpm >/dev/null
    tureen version --json
  ' 2>&1 | scrub | tee -a "$log"
  [[ ${PIPESTATUS[0]} == 0 ]]
  ok "Fedora: dnf installs the .rpm with its dependencies and the CLI runs"
fi

section "Nix flake"
if [[ ${INSTALL_NIX:-0} != 1 ]]; then
  note "not run (INSTALL_NIX=1)"
else
  cp -r "$T/pkg/nix" "$T/nix"
  "${pm[@]}" run --rm --network host -v "$T/nix:/flake" docker.io/nixos/nix:latest sh -euc '
    nix --version
    nix --extra-experimental-features "nix-command flakes" --option sandbox false --option filter-syscalls false \
      build path:/flake --out-link /tmp/result -L >/tmp/build.log 2>&1 || { tail -40 /tmp/build.log; exit 1; }
    /tmp/result/bin/tureen version --json
  ' 2>&1 | scrub | tee -a "$log"
  [[ ${PIPESTATUS[0]} == 0 ]]
  ok "Nix: the flake fetches the CLI by hash, patches it with autoPatchelfHook and the install check runs it"
fi
echo "install: PASS" | tee -a "$log"
