#!/bin/sh
# Invalid combinations must never launch a pairing listener.
set -eu
cli=$1
expect_usage() {
  status=0
  "$cli" "$@" </dev/null >/dev/null 2>&1 || status=$?
  test "$status" = 2
}
expect_usage pair unexpected
expect_usage pair --devices=127.0.0.1:1
expect_usage dev --pair --devices=127.0.0.1:1
expect_usage dev --devices=127.0.0.1:1 --usb
expect_usage devices --payload
"$cli" pair --help | grep -q -- '--usb'
