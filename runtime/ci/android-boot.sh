#!/usr/bin/env bash
# Boot only our ephemeral emulator; never select an attached device.
set -euo pipefail
if [[ ! -c /dev/kvm || ! -r /dev/kvm || ! -w /dev/kvm ]]; then
  echo "SKIPPED: packed and dev emulator install/launch (KVM unavailable)"
  exit 77
fi
tools="$ANDROID_HOME/cmdline-tools/16.0/bin"
image='system-images;android-35;google_apis;x86_64'
yes | "$tools/sdkmanager" --licenses >/dev/null || [[ ${PIPESTATUS[1]} == 0 ]]
"$tools/sdkmanager" 'emulator' "$image"
export ANDROID_AVD_HOME
ANDROID_AVD_HOME=$(mktemp -d)
printf 'no\n' | "$tools/avdmanager" create avd -n tureen-smoke -k "$image"
port=5574
"$ANDROID_HOME/emulator/emulator" -avd tureen-smoke -port "$port" -no-window -no-audio -no-snapshot -gpu swiftshader_indirect &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
adb=("$ANDROID_HOME/platform-tools/adb" -s "emulator-$port")
for ((i=0;i<120;i++)); do
  kill -0 "$pid"
  [[ $("${adb[@]}" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r') == 1 ]] && break
  sleep 2
done
[[ $("${adb[@]}" emu avd name | tr -d '\r' | sed -n '1p') == tureen-smoke ]]
"${adb[@]}" shell wm dismiss-keyguard
probe() {
  local apk=$1 package=$2 marker=$3 xml
  "${adb[@]}" install "$apk"
  "${adb[@]}" shell am start -W -n "$package/dev.tureen.host.Host"
  for ((i=0;i<30;i++)); do
    "${adb[@]}" shell uiautomator dump /sdcard/tureen-smoke.xml >/dev/null
    xml=$("${adb[@]}" shell cat /sdcard/tureen-smoke.xml)
    [[ "$xml" != *'Cannot start Tureen'* ]] || return 1
    if [[ "$xml" == *'android.webkit.WebView'* && "$xml" == *"$package"* && "$xml" == *"$marker"* ]]; then
      echo "PASSED: $package install, launch and WebView smoke"
      return 0
    fi
    sleep 1
  done
  echo "Missing WebView marker for $package" >&2
  return 1
}
probe "$1" dev.tureen.host "$3"
fixture=$(mktemp -d)
printf '<!doctype html><p>Forwarded dev fixture</p>' >"$fixture/index.html"
python3 - "$fixture" <<'PY' &
import functools, http.server, pathlib, sys
root = pathlib.Path(sys.argv[1])
handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=root)
with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as http:
    (root / "port").write_text(str(http.server_port))
    http.serve_forever()
PY
http_pid=$!
trap 'kill "$http_pid" "$pid" 2>/dev/null || true' EXIT
for ((i=0;i<50;i++)); do [[ ! -s "$fixture/port" ]] || break; sleep .1; done
"${adb[@]}" reverse --no-rebind tcp:5173 "tcp:$(cat "$fixture/port")"
probe "$2" dev.tureen.host.dev 'Forwarded dev fixture'
"${adb[@]}" reverse --remove tcp:5173
