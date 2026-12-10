#!/usr/bin/env bash
# Invoked only by a fixed, operator-installed launcher after worker approval.
set -euo pipefail
umask 077
die() { echo "ios-worker: $*" >&2; exit 2; }
[[ $# == 2 && $1 == ios-arm64 && ( $2 == "" || $2 == minimal ) ]] || die "expected ios-arm64 and minimal profile"
[[ -n ${SIGN_IDENTITY:-} && $SIGN_IDENTITY != - ]] || die "a device signing identity is required"
[[ -n ${BUNDLE_ID:-} && ${PROVISIONING_PROFILE:-} == /* && ${SIGN_ENTITLEMENTS:-} == /* ]] ||
  die "missing worker-local bundle ID, profile or entitlements"
for file in "$PROVISIONING_PROFILE" "$SIGN_ENTITLEMENTS"; do
  [[ -f "$file" && -r "$file" ]] || die "unreadable signing input"
done
for dir in project output; do
  [[ -d "$dir" && ! -L "$dir" ]] || die "invalid job directory"
done
[[ -z $(ls -A output) ]] || die "output not empty"
ci=$(cd "$(dirname "$0")" && pwd -P)
stage=$(mktemp -d "$PWD/ios-stage.XXXXXXXX")
export WEB_DIR="$stage/web" OUT_DIR="$stage/build" APP_MANIFEST="$PWD/project/tureen.json"
python3 -I "$ci/ios_stage.py" "$stage"
"$ci/ios-build.sh" iphoneos dev
[[ -s "$OUT_DIR/Tureen.app/embedded.mobileprovision" && -x "$OUT_DIR/Tureen.app/Tureen" ]] || die "incomplete device app"
mkdir "$stage/Payload"
mv "$OUT_DIR/Tureen.app" "$stage/Payload/"
(cd "$stage" && python3 -I -m zipfile -c app.ipa Payload)
mv "$stage/tureen.lock" project/tureen.lock
mv "$stage/app.ipa" output/app.ipa
