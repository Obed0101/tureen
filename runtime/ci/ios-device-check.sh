#!/usr/bin/env bash
# Linux drives both steps. The install helper runs only on the selected Mac.
set -euo pipefail
umask 077
die() { echo "ios-device-check: $*" >&2; exit 2; }
valid_selector() { [[ $1 =~ ^[a-zA-Z0-9][a-zA-Z0-9-]{0,127}$ ]]; }
valid_bundle() { [[ $1 =~ ^[A-Za-z][A-Za-z0-9-]*(\.[A-Za-z][A-Za-z0-9-]*)+$ ]]; }

if [[ ${1:-} == --install ]]; then
  [[ $(uname -s) == Darwin && $# == 6 ]] || die "expected Mac install parameters"
  device=$2 bundle=$3 team=$4 sha=$5 port=$6
  valid_selector "$device" && valid_bundle "$bundle" && [[ $team =~ ^[A-Z0-9]{10}$ &&
    $sha =~ ^[a-f0-9]{64}$ && $port =~ ^[1-9][0-9]{0,4}$ ]] || die "invalid install parameters"
  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  cd "$work"
  # Bound both the upload and extraction. No archive member chooses a local path.
  ulimit -f 262144
  cat >app.ipa
  actual=$(shasum -a 256 app.ipa)
  [[ ${actual%% *} == "$sha" ]] || die "transfer digest mismatch"
  app=Tureen.app
  mkdir -p "$app/web" "$app/_CodeSignature"
  for member in Tureen Info.plist embedded.mobileprovision tureen.json _CodeSignature/CodeResources \
      web/{index.html,asset.txt,check.js}; do
    unzip -p app.ipa "Payload/$app/$member" >"$app/$member"
    [[ -s "$app/$member" ]] || die "incomplete fixture bundle"
  done
  chmod +x "$app/Tureen"
  chmod -R a+rX "$app"
  pb=$(PATH="$PATH:/usr/libexec" command -v PlistBuddy) || die "missing PlistBuddy"
  [[ $("$pb" -c 'Print :CFBundleIdentifier' "$app/Info.plist") == "$bundle" &&
     $("$pb" -c 'Print :CFBundleSupportedPlatforms:0' "$app/Info.plist") == iPhoneOS &&
     $("$pb" -c 'Print :TureenDevOrigin' "$app/Info.plist") == "http://localhost:$port" ]] ||
    die "not the requested device dev bundle"
  codesign --verify --strict -R "=anchor apple generic and identifier \"$bundle\" and certificate leaf[subject.OU] = \"$team\"" "$app"
  xcrun devicectl device install app --device "$device" "$app" >&2
  xcrun devicectl device process launch --device "$device" --terminate-existing "$bundle" >&2
  exit 0
fi

[[ $# == 0 && $(uname -s) == Linux ]] || die "run on the Linux CLI host"
valid_selector "${MAC_SSH_ALIAS:?set the authorized Mac SSH config alias}" &&
  valid_selector "${DEVICE_ID:?select a provisioned device by identifier}" &&
  valid_bundle "${BUNDLE_ID:?set the provisioned bundle ID}" &&
  [[ ${TEAM_ID:?set the expected signing team} =~ ^[A-Z0-9]{10}$ &&
     ${WORKER_ID:?set the pinned worker ID} =~ ^wrk_[a-f0-9]{64}$ ]] || die "invalid selector"
port=${DEV_PORT:-5173}
[[ $port =~ ^[1-9][0-9]{0,4}$ ]] && ((port < 65536 && port != 80)) || die "invalid fixture port"

ci=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
server=
trap 'if [[ -n $server ]]; then kill "$server" 2>/dev/null || :; wait "$server" || :; fi; rm -rf "$work"' EXIT
mkdir "$work/project" "$work/out"
cp -R "$ci/../tests/ios/web" "$work/project/web"
# Bind the page result to this build, not a previously installed fixture.
nonce=$(python3 -c 'import secrets; print(secrets.token_hex(16))')
python3 - "$ci/../tests/ios/tureen.json" "$BUNDLE_ID" "$nonce" >"$work/project/tureen.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
m["app"]["id"] = sys.argv[2]
m["frontend"] = {"dist": "web"}
m["windows"] = [{"label": "main", "url": "/index.html?probe=" + sys.argv[3]}]
print(json.dumps(m))
PY
"${TUREEN_CLI:-tureen}" build --worker "$WORKER_ID" --target ios-arm64 --profile minimal --sign \
  --skip-frontend --project "$work/project" --out "$work/out" --json >"$work/build.json" ||
  die "build or local approval failed"
ipas=("$work/out/"*.ipa)
[[ ${#ipas[@]} == 1 && -s ${ipas[0]} && ! -L ${ipas[0]} ]] || die "expected one returned IPA"
ipa=${ipas[0]}
digest=$(b3sum <"$ipa")
python3 - "$work/build.json" "$ipa" "${digest%% *}" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
if not (r.get("ok") is True and r.get("signed") is True and
        r.get("artifact") == sys.argv[2] and r.get("blake3") == sys.argv[3]):
    sys.exit("unexpected worker artifact or digest")
PY
sha=$(sha256sum <"$ipa")
timeout 180 python3 -I "$ci/ios_fixture_server.py" "$work/project/web" "$port" "$nonce" "$work/ready" &
server=$!
while [[ ! -f $work/ready ]]; do kill -0 "$server" 2>/dev/null || die "fixture server unavailable"; sleep 0.05; done
# All remote arguments are restricted above: SSH joins them into a remote shell command.
timeout 150 ssh -T -o BatchMode=yes -o StrictHostKeyChecking=yes "$MAC_SSH_ALIAS" \
  tureen-ios-device-check --install "$DEVICE_ID" "$BUNDLE_ID" "$TEAM_ID" "${sha%% *}" "$port" <"$ipa" >&2
wait "$server" || die "no passing result from the selected fixture"
server=
printf '{"status":"VERIFIED","host":"linux","worker":"macos","target":"ios-arm64","ipaBlake3":"%s","signature":"verified","install":"passed","launch":"passed","fixture":"passed","deviceListeners":"UNVERIFIED"}\n' "${digest%% *}"
