#!/usr/bin/env bash
# Use the native POSIX packager with the verified Windows release runtime.
# The key is a throwaway fixture only for the local store, never a deliverable.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(dirname "$here")
out=$1
version=$2
work=$(mktemp -d "${WORK:?}/cross-package.XXXXXX")
minisign -G -W -p "$work/pub" -s "$work/sec" >/dev/null
cmake -S "$src" -B "$work/host" -G Ninja -DTUREEN_PAL=none -DTUREEN_TESTS=OFF -DTUREEN_APPS=OFF \
  -DCMAKE_BUILD_TYPE=Release -DTUREEN_TRUSTED_KEYS="$(sed -n 2p "$work/pub")"
cmake --build "$work/host" --target tureen tureen-release
cp "$src/NOTICES.txt" "$work/THIRD_PARTY_NOTICES.txt"
manifest=$("$work/host/tureen-release" runtime --version "$version" --target windows-x64 --profile minimal \
  --flavor release --out "$work/origin" "$out/tureen-runtime.exe" "$work/THIRD_PARTY_NOTICES.txt")
minisign -Sm "$manifest" -s "$work/sec"
export TUREEN_HOME="$work/store"
cp -R "$src/apps/modules" "$work/project"
"$work/host/tureen" build --project "$work/project" --target windows-x64 --out "$out" --origin "$work/origin" --json
archives=("$out/"*.zip)
[[ ${#archives[@]} == 1 ]]
app_version=$(python3 - "${archives[0]}" "$out/tureen-runtime.exe" "$work/reference.tpak" <<'PY'
from pathlib import Path
import sys, zipfile
archive, exe = map(Path, sys.argv[1:3])
with zipfile.ZipFile(archive) as z:
    path, = (p for p in z.namelist() if p.endswith(".exe"))
    if z.read(path) != exe.read_bytes() or path[:-4] + ".tpak" not in z.namelist():
        sys.exit("Windows archive does not contain the verified runtime and pack")
    Path(sys.argv[3]).write_bytes(z.read(path[:-4] + ".tpak"))
    prefix, suffix = path.split("/")[0] + "-", "-windows-x64.zip"
    if not archive.name.startswith(prefix) or not archive.name.endswith(suffix):
        sys.exit("unexpected Windows archive name")
    print(archive.name[len(prefix):-len(suffix)])
PY
)
"$work/host/tureen-release" verify-pack "$work/reference.tpak"
/usr/bin/python3 "$here/release_sbom.py" "${archives[0]}" --kind app --platform windows --version "$app_version" \
  --binary "$out/tureen-runtime.exe" --schemas "$WORK/schemas"
