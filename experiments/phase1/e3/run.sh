#!/usr/bin/env bash
# E3 on Linux: call lifecycle on WebKitGTK. Round trips with a native clock,
# 10,000 calls in flight (with and without the in-flight limit),
# cancellation of timer-based and blocking calls, navigation and window
# close with calls and streams in flight, a credit-limited byte stream, and
# leak checks (host object counters over many windows, plus an
# AddressSanitizer/LeakSanitizer build).
# Intended for a disposable Linux builder (Debian/Ubuntu, sudo available).
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="${WORK:-/var/tmp/tureen-e3}"
RES="${RES:-$HERE/results}"
RUNS="${RUNS:-3}"
CYCLES="${CYCLES:-20}"
ASAN_CYCLES="${ASAN_CYCLES:-5}"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }

log "dependencies"
sudo apt-get update -qq
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  libwebkit2gtk-4.1-dev build-essential pkg-config xvfb xauth python3 clang llvm libclang-rt-dev >/dev/null
{
  echo "date: $(date -u +%FT%TZ)"
  uname -sr | sed -E 's/(-[A-Za-z][A-Za-z0-9]*)+$/-builder/'
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cpus: $(nproc)"; free -m | sed -n 2p
  echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
  echo "cc: $(cc --version | head -1)"
  echo "clang: $(clang --version | head -1)"
} | tee "$RES/probe.txt"

log "build"
FLAGS=$(pkg-config --cflags --libs webkit2gtk-4.1 libsoup-3.0)
cc -O2 -Wall -Wextra -o "$WORK/e3-host" "$HERE/host.c" $FLAGS
clang -O1 -g -fno-omit-frame-pointer -fsanitize=address -o "$WORK/e3-host-asan" "$HERE/host.c" $FLAGS

log "runs ($RUNS, $CYCLES window cycles each)"
for i in $(seq 1 "$RUNS"); do
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$WORK/e3-host" "$HERE/page.html" "$RES/run-$i.json" "$CYCLES"
done

log "AddressSanitizer run ($ASAN_CYCLES window cycles)"
rm -f "$WORK"/asan.*
export ASAN_SYMBOLIZER_PATH="$(command -v llvm-symbolizer)"
ASAN_OPTIONS="detect_leaks=1:fast_unwind_on_malloc=0:malloc_context_size=40:log_path=$WORK/asan" \
  xvfb-run -a -s "-screen 0 1280x800x24" python3 "$HERE/measure.py" "$WORK/e3-host-asan" "$HERE/page.html" "$RES/asan-run.json" "$ASAN_CYCLES"
python3 - "$WORK" "$RES/asan-report.json" <<'PY'
# Group leak reports by the innermost host function on the allocation stack.
# "main" means the allocation happened inside a library called directly from
# main (gtk_init, the main loop), not inside a host callback.
import collections, glob, json, re, sys
work, out = sys.argv[1], sys.argv[2]
errors, groups = [], collections.defaultdict(lambda: {"reports": 0, "bytes": 0, "libs": collections.Counter()})
total = 0
for f in glob.glob(work + "/asan.*"):
    text = open(f, errors="replace").read()
    errors += [m.group(1)[:200] for m in re.finditer(r"ERROR: AddressSanitizer: ([^\n]*)", text)]
    for block in re.split(r"\n(?=(?:Direct|Indirect) leak of )", text):
        m = re.match(r"(Direct|Indirect) leak of (\d+) byte", block)
        if not m:
            continue
        total += 1
        frames = [l for l in block.splitlines()[1:] if re.match(r"\s*#\d+", l)]
        host = next((re.search(r" in (\w+) .*host\.c:(\d+)", l) for l in frames if "host.c" in l), None)
        key = f"{m.group(1)} via {host.group(1)}" if host else f"{m.group(1)} via (no host frame)"
        lib = next((re.search(r"\(([^/()]*/)*([^/()+]+)\+0x", l).group(2) for l in frames[1:]
                    if re.search(r"\(([^/()]*/)*([^/()+]+)\+0x", l) and "asan" not in l), "?")
        g = groups[key]; g["reports"] += 1; g["bytes"] += int(m.group(2)); g["libs"][lib] += 1
rep = {"asan_errors": errors, "leak_reports_total": total,
       "by_innermost_host_function": {k: {"reports": v["reports"], "bytes": v["bytes"], "first_library": dict(v["libs"].most_common(4))}
                                      for k, v in sorted(groups.items(), key=lambda kv: -kv[1]["bytes"])}}
json.dump(rep, open(out, "w"), indent=2)
print(json.dumps(rep, indent=1))
PY

python3 "$HERE/summary.py" "$RES" | tee "$RES/SUMMARY.md"
log "done"
