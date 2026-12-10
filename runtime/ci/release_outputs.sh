#!/usr/bin/env bash
# Collect only the deliverables whose verification passed. Never copy the dist test-key CLI.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
platform=$1
work=${WORK:?missing verified build directory}
out=${RELEASE_OUT:?missing release output directory}/$platform
mkdir -p "$out"
[[ -z "$(ls -A "$out")" ]] || { echo "expected empty release output" >&2; exit 1; }
write_bom() {
  /usr/bin/python3 "$here/release_sbom.py" "$1" --kind "$2" --platform "$platform" --version "$3" \
    --profile "$4" --binary "$5" --schemas "$work/schemas"
}
if [[ $platform == linux ]]; then
  version=$("$work/release/tureen" version --json | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')
  strip -o "$out/tureen" "$work/release/tureen"
  write_bom "$out/tureen" cli "$version" minimal "$out/tureen"
  for profile in minimal full; do
    bin=bins; app=out1
    if [[ $profile == full ]]; then bin=bins-full; app=out-todo; fi
    runtime="$out/tureen-runtime-$profile"
    cp "$work/distcheck/$bin/tureen-runtime" "$runtime"
    python3 "$here/verify_binary.py" "$runtime"
    write_bom "$runtime" runtime "$version" "$profile" "$runtime"
    archives=("$work/distcheck/$app/"*.tar.gz)
    [[ ${#archives[@]} == 1 && -f ${archives[0]} ]]
    artifact="$out/$(basename "${archives[0]}")"
    cp "${archives[0]}" "$artifact"
    # Validate the SBOM's dependency source against the already scanned image.
    app_version=$(python3 - "$artifact" "$runtime" <<'PY'
from pathlib import Path
import hashlib, sys, tarfile
with tarfile.open(sys.argv[1]) as t:
    exe, = (m for m in t.getmembers() if m.isfile() and m.mode & 0o111)
    if hashlib.sha256(t.extractfile(exe).read()).digest() != hashlib.sha256(Path(sys.argv[2]).read_bytes()).digest():
        sys.exit("packaged executable differs from verified runtime")
    slug = exe.name.split("/")[0]
    name = Path(sys.argv[1]).name
    assert name.startswith(slug + "-") and name.endswith("-linux-x64.tar.gz")
    print(name[len(slug)+1:-len("-linux-x64.tar.gz")])
PY
)
    write_bom "$artifact" app "$app_version" "$profile" "$runtime"
  done
  # Release builds must run on the oldest supported glibc (target matrix).
  if [[ -n ${GLIBC_FLOOR:-} ]]; then
    python3 "$here/glibc_floor.py" --max "$GLIBC_FLOOR" "$out/tureen" "$out/tureen-runtime-minimal" "$out/tureen-runtime-full"
  fi
elif [[ $platform == windows ]]; then
  version=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["runtime"])' "$work/rt-version-msvc.log")
  export WV2_VERSION=$(cat "$work/wv2/version")
  for name in tureen tureen-runtime; do
    file="$out/$name.exe"
    cp "$work/build-msvc/$name.exe.stripped" "$file"
    kind=cli
    if [[ $name == tureen-runtime ]]; then kind=runtime; python3 "$here/verify_binary.py" "$file"; fi
    write_bom "$file" "$kind" "$version" minimal "$file"
  done
  "$here/windows_package.sh" "$out" "$version"
else
  exit 2
fi
if [[ -n ${RELEASE_TAG:-} && $RELEASE_TAG != "v$version" ]]; then
  echo "release tag does not match built runtime version" >&2
  exit 1
fi
cp "$here/../NOTICES.txt" "$out/THIRD_PARTY_NOTICES.txt"
