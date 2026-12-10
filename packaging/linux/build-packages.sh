#!/usr/bin/env bash
# Build .deb and .rpm packages of the released Linux CLI.
#   build-packages.sh <assets dir> <out dir> [deb] [rpm]
# <assets dir> holds the flat release files `tureen` and
# `THIRD_PARTY_NOTICES.txt`. Both are checked against the hashes that
# render.py took from the signed SHA256SUMS (release.env) before packaging.
# deb needs dpkg-deb and dpkg-shlibdeps (dpkg-dev); rpm needs rpmbuild.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=/dev/null
. "$here/release.env"
assets=$(cd "${1:?assets directory}" && pwd)
mkdir -p "${2:?output directory}"
out=$(cd "$2" && pwd)
shift 2
formats=("$@")
(( ${#formats[@]} )) || formats=(deb rpm)

check() { # check <file> <sha256>
  [[ $(sha256sum "$1" | cut -d ' ' -f 1) == "$2" ]] || { echo "$1 does not match the signed SHA256SUMS" >&2; exit 1; }
}
check "$assets/tureen" "$CLI_SHA256"
check "$assets/THIRD_PARTY_NOTICES.txt" "$NOTICES_SHA256"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for format in "${formats[@]}"; do
  case $format in
    deb)
      root="$work/deb/root"
      install -Dm755 "$assets/tureen" "$root/usr/bin/tureen"
      install -Dm644 "$assets/THIRD_PARTY_NOTICES.txt" "$root/usr/share/doc/tureen/copyright"
      # dpkg-shlibdeps derives Depends from the ELF imports and the host's
      # shlibs files, so build on the oldest Debian or Ubuntu you support.
      mkdir -p "$work/deb/debian"
      printf 'Source: tureen\n\nPackage: tureen\nArchitecture: amd64\n' >"$work/deb/debian/control"
      depends=$(cd "$work/deb" && dpkg-shlibdeps -O -e root/usr/bin/tureen 2>/dev/null |
        sed -n 's/^shlibs:Depends=//p')
      [[ -n $depends ]] || { echo "dpkg-shlibdeps found no dependencies" >&2; exit 1; }
      mkdir -p "$root/DEBIAN"
      cat >"$root/DEBIAN/control" <<EOF
Package: tureen
Version: $DEB_VERSION
Architecture: amd64
Maintainer: Tureen Contributors <noreply@tureen.invalid>
Depends: $depends
Section: devel
Priority: optional
Homepage: $HOMEPAGE
Description: Developer CLI for apps on the shared Tureen runtime
 Creates, runs, tests and packages Tureen apps. Runtimes are downloaded
 into a per-user store and checked against the release key pinned in the
 CLI.
EOF
      # mktemp creates mode 700 directories; packages need 755.
      chmod -R u=rwX,go=rX "$root"
      dpkg-deb --root-owner-group -Zxz --build "$root" "$out/tureen_${DEB_VERSION}_amd64.deb" >/dev/null
      echo "$out/tureen_${DEB_VERSION}_amd64.deb"
      ;;
    rpm)
      top="$work/rpm"
      mkdir -p "$top/SOURCES"
      cp "$assets/tureen" "$assets/THIRD_PARTY_NOTICES.txt" "$top/SOURCES/"
      rpmbuild -bb --quiet --define "_topdir $top" --define "_build_id_links none" "$here/tureen.spec" >/dev/null
      find "$top/RPMS" -name '*.rpm' -exec cp {} "$out/" \; -exec sh -c 'echo "$1/$(basename "$2")"' _ "$out" {} \;
      ;;
    *) echo "unknown format: $format" >&2; exit 2 ;;
  esac
done
