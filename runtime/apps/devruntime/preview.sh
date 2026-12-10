#!/bin/sh
set -eu
dir=$(dirname "$(readlink -f -- "$0")")
case "${1:-}" in
  --pair|--serve|--forget)
    if [ ! -x "$dir/tureen-device" ]; then
      echo 'This Preview was built without the paired-device transport.' >&2
      exit 4
    fi
    exec "$dir/tureen-device" "$@";;
esac
if [ "$#" != 1 ]; then
  echo 'Usage: tureen-preview <trusted local project directory> | --pair | --serve APP_ID ADDRESS | --forget APP_ID PIN' >&2
  exit 2
fi
export TUREEN_DEV_RUNTIME="$dir/tureen-dev-runtime"
"$TUREEN_DEV_RUNTIME" --check-project "$1"
exec "$dir/tureen" dev --no-vite --project "$1"
