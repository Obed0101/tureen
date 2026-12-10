#!/usr/bin/env bash
# Rehearse the offline signing of a release candidate with a throwaway key.
# Needs WORK (verified build tree) and RELEASE_OUT (release_outputs.sh linux).
# Neither the throwaway key nor the CLI that trusts it leaves $WORK.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${WORK:?missing verified build directory}
outputs=${RELEASE_OUT:?missing release output directory}
rc="$work/candidate"
/usr/bin/python3 "$here/release_prepare.py" --outputs "$outputs" --tool "$work/release/tureen-release" --out "$rc"

key="$work/rehearsal-key"
mkdir -p "$key"
minisign -G -W -f -p "$key/pub" -s "$key/sec" >/dev/null
while read -r f; do
  minisign -S -s "$key/sec" -m "$rc/$f" -t "tureen release rehearsal" >/dev/null
  minisign -V -q -p "$key/pub" -m "$rc/$f"
done <"$rc/TO_SIGN.txt"
(cd "$rc" && sha256sum --quiet -c SHA256SUMS)

pub=$(tail -1 "$key/pub")
cmake -S "$here/.." -B "$work/rehearsal-cli" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DTUREEN_TRUSTED_KEYS=$pub" >/dev/null
cmake --build "$work/rehearsal-cli" --target tureen >/dev/null
cli="$work/rehearsal-cli/tureen"
TUREEN_HOME="$work/rehearsal-home" "$cli" cache import "$rc/origin" --json >"$work/rehearsal-import.json"
python3 - "$work/rehearsal-import.json" <<'PY'
import json, sys
got = json.load(open(sys.argv[1]))
items = got.get("imported") or got.get("result", {}).get("imported")
assert sorted(i["profile"] for i in items) == ["full", "minimal"], items
assert all(i["flavor"] == "release" and i["target"] == "linux-x64" for i in items), items
PY

# A manifest changed after signing must be refused.
cp -r "$rc/origin" "$work/rehearsal-tampered"
manifest=$(find "$work/rehearsal-tampered" -name 'runtime-linux-x64-minimal-release.json')
printf ' ' >>"$manifest"
rc_code=0
TUREEN_HOME="$work/rehearsal-home2" "$cli" cache import "$work/rehearsal-tampered" --json \
  >"$work/rehearsal-tampered.json" || rc_code=$?
[[ $rc_code == 6 ]] && grep -q E_SIGNATURE "$work/rehearsal-tampered.json" \
  || { echo "tampered manifest was not rejected" >&2; exit 1; }
echo "release candidate rehearsal: PASS"
