#!/bin/sh
# Builds and runs the S0a macOS transparency spike. Modes:
#   0  public APIs only (the gate)
#   1  private drawsBackground KVC control (diagnostic only, not acceptable)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${OUT:-$(mktemp -d)}
trap 'rm -rf "$out"' EXIT
clang++ -std=c++17 -fobjc-arc -Wno-deprecated-declarations \
  -framework Cocoa -framework WebKit -framework Metal -framework QuartzCore \
  "$here/s0a_macos.mm" -o "$out/s0a"
"$out/s0a" "${1:-0}"
