#!/usr/bin/env bash
# Apply the Tureen port overlay to a Pomotroid checkout at the pinned commit.
# Usage: apply.sh <checkout> <tureen repository root>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
app="$1"; repo="$2"
mkdir -p "$app/src/tureen-shim/sdk"
cp "$here"/shim/*.ts "$here/externalize-inline.mjs" "$app/src/tureen-shim/"
cp "$repo"/sdk/api/src/*.ts "$app/src/tureen-shim/sdk/"
cp "$here/vite.config.js" "$here/tureen.json" "$app/"
# The port replaces the Rust backend, so the Rust crate is not part of it.
rm -rf "$app/src-tauri"
