#!/usr/bin/env bash
# Build the example sidecar for the host target, refresh generated bindings and
# compile the TypeScript page into web/dist/ with tsc. Run from anywhere.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
tureen="${TUREEN:-tureen}"
cxx="${CXX:-c++}"
tsc="${TSC:-tsc}"

mkdir -p "$here/plugins/hello/prebuilt/linux-x64"
if [ "$(uname -s)" != "Linux" ]; then
  echo "build.sh: the committed example target is linux-x64; add your target to tureen-plugin.json and compile manually" >&2
  exit 1
fi
"$cxx" -std=c++17 -O2 -Wall -Wextra -I"$root/sdk/cpp" \
  "$here/plugins/hello/sidecar/hello_sidecar.cpp" \
  -o "$here/plugins/hello/prebuilt/linux-x64/hello-sidecar"

(cd "$here" && "$tureen" plugin lock && "$tureen" plugin verify && "$tureen" plugin generate hello)

if command -v "$tsc" >/dev/null 2>&1; then
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' EXIT
  mkdir -p "$tmp/web" "$tmp/plugins/hello/js"
  cp "$root/sdk/api/src/core.ts" "$tmp/core.ts"
  cp "$here/web/main.ts" "$tmp/web/main.ts"
  cp "$here/plugins/hello/js/index.ts" "$tmp/plugins/hello/js/index.ts"
  # The generated binding imports @tureen/api; in this standalone example the
  # SDK core.ts is compiled next to it, so point the import at that module.
  python3 - "$tmp/plugins/hello/js/index.ts" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
s = p.read_text().replace('from "@tureen/api"', 'from "../../../core.js"')
p.write_text(s)
PY
  mkdir -p "$here/web/dist"
  "$tsc" --target ES2020 --module ES2020 --moduleResolution bundler --lib ES2020,DOM \
    --strict --rootDir "$tmp" --outDir "$here/web/dist" \
    "$tmp/core.ts" "$tmp/web/main.ts" "$tmp/plugins/hello/js/index.ts"
else
  echo "build.sh: tsc not found; using the committed web/dist/ JavaScript" >&2
fi
echo "built $here/plugins/hello/prebuilt/linux-x64/hello-sidecar"
