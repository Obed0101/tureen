#!/bin/sh
set -eu
cli=$1 runtime=$2 profile=$3 out=$4 src=$5
name=tureen-preview-$profile
work=$(mktemp -d "$out/preview.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
dir=$work/$name
mkdir "$dir"
install -m755 "$cli" "$dir/tureen"
install -m755 "$runtime" "$dir/tureen-dev-runtime"
if [ -n "${6:-}" ]; then
  install -m755 "$6" "$dir/tureen-device"
fi
install -m644 "$src/NOTICES.txt" "$dir/THIRD_PARTY_NOTICES.txt"
install -m755 "$src/apps/devruntime/preview.sh" "$dir/tureen-preview"
tar -C "$work" --sort=name --mtime="@${SOURCE_DATE_EPOCH:-0}" --numeric-owner --owner=0 --group=0 \
  -czf "$work/$name.tar.gz" "$name"
mv "$work/$name.tar.gz" "$out/$name.tar.gz"
