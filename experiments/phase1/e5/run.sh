#!/usr/bin/env bash
# E5 on Linux: byte channel between page and native host on WebKitGTK.
# Custom-scheme fetch (request and response bodies, streamed responses)
# against base64 over script messages, 1 KiB to 16 MiB, plus a 256 MiB
# stream, a backpressure probe and a streaming-upload check.
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e5}"
RES="${RES:-$HERE/results}"
RUNS="${RUNS:-5}"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  libwebkit2gtk-4.1-dev build-essential pkg-config xvfb xauth python3 >/dev/null
{
  echo "date: $(date -u +%FT%TZ)"
  uname -sr | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/'
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cpus: $(nproc)"; free -m | sed -n 2p
  echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
  echo "libsoup: $(pkg-config --modversion libsoup-3.0)"
  echo "cc: $(cc --version | head -1)"
} | tee "$RES/probe.txt"

log "API availability (from the GObject introspection data of the installed WebKitGTK)"
python3 - "$RES/api-versions.json" <<'PY'
import glob, json, re, sys
gir = sorted(glob.glob("/usr/share/gir-1.0/WebKit2-4.1.gir"))
want = ["webkit_uri_scheme_request_get_http_body", "webkit_uri_scheme_request_get_http_method",
        "webkit_uri_scheme_response_new", "webkit_uri_scheme_response_set_http_headers",
        "webkit_uri_scheme_request_finish_with_response",
        "webkit_user_content_manager_register_script_message_handler_with_reply",
        "webkit_script_message_reply_return_value", "webkit_web_view_evaluate_javascript",
        "webkit_security_manager_register_uri_scheme_as_cors_enabled"]
res = {"gir": gir[0] if gir else None, "since": {}}
if gir:
    text = open(gir[0]).read()
    for w in want:
        m = re.search(r'<(?:method|function|constructor)[^>]*c:identifier="%s"[^>]*>' % w, text)
        v = re.search(r'version="([^"]+)"', m.group(0)) if m else None
        res["since"][w] = v.group(1) if v else ("present, no version" if m else "missing")
json.dump(res, open(sys.argv[1], "w"), indent=2)
print(json.dumps(res, indent=2))
PY

log "build"
cc -O2 -o "$WORK/e5-host" "$HERE/host.c" $(pkg-config --cflags --libs webkit2gtk-4.1 libsoup-3.0)

log "run ($RUNS runs)"
for i in $(seq 1 "$RUNS"); do
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$WORK/e5-host" "$HERE/page.html" "$RES/run-$i.json"
done
python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
log "done"
