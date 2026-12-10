#!/usr/bin/env bash
# Ephemeral identities stay outside the APK, repository and result artifacts.
set -euo pipefail
umask 077
here=$(cd "$(dirname "$0")" && pwd)
dir=${1:?supply a scratch directory}
mkdir -p "$dir/keys"
export PAIR_TEST_PASS
PAIR_TEST_PASS=$(openssl rand -hex 16)
for id in host device other-curve expired; do
  curve=secp256r1
  dates=(-validity 2)
  if [[ $id == other-curve ]]; then curve=secp384r1; fi
  if [[ $id == expired ]]; then dates=(-startdate -10d -validity 1); fi
  keytool -genkeypair -alias identity -dname "CN=$id" -keyalg EC -groupname "$curve" \
    "${dates[@]}" -keystore "$dir/keys/$id.p12" -storetype PKCS12 -storepass:env PAIR_TEST_PASS >/dev/null
done
javac -cp "$dir" -d "$dir" "$here/../../android/src/dev/java/dev/tureen/host/PinnedPeer.java" \
  "$here/PairTrustTest.java" "$here/LinuxPeerTest.java"
java -cp "$dir" dev.tureen.host.PairTrustTest "$dir/keys"
mkdir -m 700 "$dir/keyring-home" "$dir/keyring-run"
HOME="$dir/keyring-home" XDG_RUNTIME_DIR="$dir/keyring-run" XDG_DATA_HOME="$dir/keyring-home/data" \
  XDG_CONFIG_HOME="$dir/keyring-home/config" dbus-run-session -- bash -ec '
    printf "%s" "$PAIR_TEST_PASS" | gnome-keyring-daemon --unlock --components=secrets >/dev/null
    gnome-keyring-daemon --start --components=secrets >/dev/null
    exec java -Djava.library.path="$1" -cp "$1" dev.tureen.host.LinuxPeerTest "$1/keys" "$1/linux-peer"
  ' -- "$dir"
