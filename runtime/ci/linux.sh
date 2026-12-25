#!/usr/bin/env bash
# Linux CI for the runtime: build, unit tests, ASan/UBSan, fuzzers, app
# self-tests under Xvfb, listening-socket check and the IPC benchmark.
# For a disposable Debian/Ubuntu builder with sudo, or a CI runner.
#   STAGES="markers generate sdk build test sanitize fuzz apps sockets bench devloop inspector dist" (default: all)
#   safety (opt-in): Clang Layer 1 and clang-tidy; incomplete runs fail
#   tsan (opt-in): ThreadSanitizer build, unit tests and GTK app self-tests
#   DEVLOOP_MODES="static vite" for the devloop stage (Phase 4 live reload and agent task)
#   dist: Phase 5 runtime store, signed downloads, `tureen build` and storage benchmark
#   packages (opt-in): installer metadata, extraction, WebView self-tests and the Linux Preview tarball
#   install (opt-in, after supply): CLI installers and package recipes in packaging/
#     (INSTALL_CONTAINERS=1, INSTALL_SOURCE=1 and INSTALL_NIX=1 add podman tests)
#   hardening-bench (opt-in, after dependencies): Release builds with TUREEN_HARDENING=ON and OFF
#     (hb-on, hb-off); stripped sizes, hello self-test wall time and peak RSS (/usr/bin/time -v)
#     and the IPC benchmark, BENCH_RUNS each, written to $RES/hardening-cost.md
#   FUZZ_SECONDS=60 per fuzzer, BENCH_RUNS=5
#   GEN_ALLOW_DRIFT=1 accepts regenerated files that differ from the committed ones
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR

HERE="$(cd "$(dirname "$0")" && pwd)"
if [[ "${STAGES:-}" == android ]]; then exec "$HERE/android.sh"; fi
SRC="$(dirname "$HERE")"
WORK="${WORK:-/var/tmp/tureen-runtime}"
RES="${RES:-$WORK/results}"
STAGES="${STAGES:-markers generate sdk build test sanitize fuzz apps sockets bench devloop inspector dist agenttests}"
DEVLOOP_MODES="${DEVLOOP_MODES:-static vite}"
FUZZ_SECONDS="${FUZZ_SECONDS:-60}"
BENCH_RUNS="${BENCH_RUNS:-5}"
mkdir -p "$WORK" "$RES"
log() { printf '\n== %s\n' "$*"; }
has() { [[ " $STAGES " == *" $1 "* ]]; }
xrun() { xvfb-run -a -s "-screen 0 1280x800x24" "$@"; }

if has supply; then
  # Keep a failed or interrupted run distinguishable from a successful gate.
  printf 'supply: STARTED\n' > "$RES/supply.txt"
  trap 'rc=$?; if (( rc != 0 )); then echo "supply: FAIL (exit $rc)" >> "$RES/supply.txt"; fi' EXIT
fi

if has docs; then
  log "static documentation and internal links"
  ROOT="$(dirname "$SRC")"
  DOCS_WORK="$(mktemp -d "$WORK/docs.XXXXXXXX")"
  if ! python3 -m pip --version >/dev/null 2>&1; then
    sudo apt-get update -qq
    sudo apt-get install -y -qq --no-install-recommends python3-pip
  fi
  python3 -m pip install --disable-pip-version-check --only-binary=:all: --no-deps --require-hashes \
    --target "$DOCS_WORK/lib" -r "$ROOT/scripts/docsite/requirements.txt"
  PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$DOCS_WORK/lib" python3 "$ROOT/scripts/docsite/build.py" "$DOCS_WORK/html"
  python3 "$ROOT/scripts/docsite/check.py" "$DOCS_WORK/html"
  echo "Documentation site: $DOCS_WORK/html"
  if [[ "$STAGES" == docs ]]; then exit 0; fi
fi

# Unsafe-marker rules and budget of the C++ safety profile; needs only Python.
if has markers; then
  log "unsafe marker rules and budget"
  python3 "$SRC/../scripts/check-unsafe-markers.py" | tee "$RES/unsafe-markers.txt"
  if [[ "$STAGES" == markers ]]; then exit 0; fi
fi

# Portable host contract only; no Apple SDK, GTK or fetched CMake dependencies.
if [[ "$STAGES" == ios-host ]]; then
  if ! command -v cmake >/dev/null || ! command -v make >/dev/null || ! command -v c++ >/dev/null ||
     ! command -v cc >/dev/null || ! command -v unzip >/dev/null || ! command -v shasum >/dev/null; then
    sudo apt-get update -qq
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
      cmake make g++ unzip libdigest-sha-perl
  fi
  for script in ios-build ios-worker-adapter ios-device-check; do bash -n "$HERE/$script.sh"; done
  python3 -I "$SRC/tests/ios/test_worker.py" 2>&1 | tee "$RES/ios-worker-contract.txt"
  python3 -I -B "$SRC/fuzz/fuzz_ios_asset_path.py" | tee -a "$RES/ios-worker-contract.txt"
  cmake -S "$SRC" -B "$WORK/ios-host" -DTUREEN_PAL=none -DTUREEN_CLI=OFF -DTUREEN_FETCH_DEPS=OFF
  cmake --build "$WORK/ios-host" --target test_ios_host test_runtime
  ctest --test-dir "$WORK/ios-host" -R '^(ios_host|runtime)$' --output-on-failure | tee "$RES/ios-host.txt"
  exit 0
fi

# The migration CLI and its lexical analyzer need neither a WebView nor the store.
if has migrate; then
  log "migration fixtures and bounded source-analyzer fuzz smoke"
  if ! command -v clang++ >/dev/null || ! command -v cmake >/dev/null ||
     ! test -f "$(clang -print-resource-dir)/lib/linux/libclang_rt.fuzzer-x86_64.a"; then
    sudo apt-get update -qq
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends cmake make clang libclang-rt-dev >/dev/null
  fi
  cmake -S "$SRC" -B "$WORK/migrate" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_PAL=none -DTUREEN_APPS=OFF -DTUREEN_FETCH_DEPS=OFF -DTUREEN_FUZZ=ON -DTUREEN_SANITIZE=ON
  cmake --build "$WORK/migrate" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}" --target tureen tureen-opgen fuzz_migrate
  ctest --test-dir "$WORK/migrate" --output-on-failure -R '^cli_migrate(_port)?$' | tee "$RES/migrate-tests.txt"
  mkdir -p "$WORK/migrate-seeds"
  cp "$SRC/fuzz/corpus/migrate/"* "$WORK/migrate-seeds/"
  "$WORK/migrate/fuzz_migrate" -runs=2048 "$WORK/migrate-seeds" 2>&1 | tee "$RES/migrate-fuzz.txt"
  if [ "$STAGES" = migrate ]; then exit 0; fi
fi

log "dependencies"
if [ "${SKIP_DEPS:-0}" != 1 ]; then
  sudo apt-get update -qq
  if [ "$STAGES" = worker ]; then
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
      build-essential cmake ninja-build libssl-dev zlib1g-dev openssl minisign python3 iproute2 util-linux >/dev/null
  else
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
      build-essential cmake ninja-build pkg-config clang lld llvm libwebkit2gtk-4.1-dev \
      xvfb xauth iproute2 python3 python3-jsonschema python3-yaml libssl-dev zlib1g-dev openssl curl ca-certificates \
      libsecret-1-dev libqrcodegen-dev avahi-utils gnome-keyring xdotool dbus python3-gi gir1.2-glib-2.0 desktop-file-utils >/dev/null
    v=$(clang --version | sed -nE 's/.*clang version ([0-9]+).*/\1/p' | head -1)
    # Ubuntu 22.04 has no minisign package: use the upstream static build,
    # pinned by the hash of the signed 0.12 release archive.
    if apt-cache show minisign >/dev/null 2>&1; then
      sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends minisign >/dev/null
    elif ! command -v minisign >/dev/null; then
      ms="$(mktemp -d)"
      curl -fsSL -o "$ms/m.tgz" https://github.com/jedisct1/minisign/releases/download/0.12/minisign-0.12-linux.tar.gz
      echo "9a599b48ba6eb7b1e80f12f36b94ceca7c00b7a5173c95c3efc88d9822957e73  $ms/m.tgz" | sha256sum -c --quiet
      tar -xzf "$ms/m.tgz" -C "$ms" minisign-linux/x86_64/minisign 2>/dev/null
      sudo install -m 0755 "$ms/minisign-linux/x86_64/minisign" /usr/local/bin/minisign
    fi
    # Older distributions ship the sanitizer runtimes with clang itself.
    rt=()
    for p in "libclang-rt-$v-dev" "libfuzzer-$v-dev"; do
      apt-cache show "$p" >/dev/null 2>&1 && rt+=("$p")
    done
    [ ${#rt[@]} = 0 ] || sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends "${rt[@]}" >/dev/null
  fi
fi
{
  echo "date: $(date -u +%FT%TZ)"
  echo "kernel: $(uname -s) $(uname -r | cut -d. -f1,2)"; echo "arch: $(uname -m)"
  grep -E '^PRETTY_NAME=' /etc/os-release || true
  echo "cpus: $(nproc)"; free -m | awk '/Mem:/{print "memory: " $2 " MiB"}'
  [ "$STAGES" = worker ] || echo "webkitgtk: $(pkg-config --modversion webkit2gtk-4.1)"
  [ "$STAGES" = worker ] || echo "gtk: $(pkg-config --modversion gtk+-3.0)"
  echo "gcc: $(gcc -dumpfullversion)"; [ "$STAGES" = worker ] || echo "clang: $(clang --version | head -1)"
  echo "cmake: $(cmake --version | head -1)"
  echo "openssl: $(openssl version | awk '{print $2}')"
} | tee "$RES/probe.txt"

build() { # build <dir> <cmake args...>
  local dir="$1"; shift
  local -a targets=()
  if [[ -n ${BUILD_TARGETS:-} ]]; then
    read -ra targets <<< "$BUILD_TARGETS"
    targets=(--target "${targets[@]}")
  fi
  cmake -S "$SRC" -B "$dir" -G Ninja "$@" >"$dir.configure.log" 2>&1 || { cat "$dir.configure.log"; return 1; }
  cmake --build "$dir" "${targets[@]}" >"$dir.build.log" 2>&1 || { tail -80 "$dir.build.log"; return 1; }
  grep -E "warning:" "$dir.build.log" | sed "s|$SRC/||g" | sort -u > "$dir.warnings.txt" || true
}

if has supply; then
  /usr/bin/python3 "$SRC/../scripts/check-action-pins.py"
  echo "workflow action pins: PASS" >> "$RES/supply.txt"
  /usr/bin/python3 "$HERE/test_ci_policy.py"
  if ! has build; then
    # The CLI collected by supply must not trust the dist fixture key.
    cmake -S "$SRC" -B "$WORK/release" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_TRUSTED_KEYS=
    cmake --build "$WORK/release" --target tureen tureen-release
  fi
fi

if has generate; then
  log "generated operation code, SDK and docs (tureen-opgen)"
  ROOT="$(dirname "$SRC")"
  GEN_PATHS=(runtime/src/generated sdk/api/src docs/reference)
  rm -rf "$WORK/gen-before"; mkdir -p "$WORK/gen-before"
  for p in "${GEN_PATHS[@]}"; do
    [ -d "$ROOT/$p" ] && mkdir -p "$WORK/gen-before/$p" && cp -r "$ROOT/$p/." "$WORK/gen-before/$p/"
  done
  cmake -S "$SRC" -B "$WORK/gen" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_PAL=none -DTUREEN_TESTS=OFF \
    -DTUREEN_APPS=OFF >"$WORK/gen.configure.log" 2>&1 || { cat "$WORK/gen.configure.log"; exit 1; }
  cmake --build "$WORK/gen" --target generate 2>&1 | tail -5
  drift=0
  for p in "${GEN_PATHS[@]}"; do
    diff -r "$WORK/gen-before/$p" "$ROOT/$p" >/dev/null 2>&1 || { echo "drift: $p"; drift=1; }
  done
  if [ "$drift" = 1 ] && [ "${GEN_ALLOW_DRIFT:-0}" != 1 ]; then
    echo "generated files differ from ops/*.json; run the generate target and commit the result" >&2
    exit 1
  fi
  echo "generated files: $([ "$drift" = 0 ] && echo "up to date" || echo "regenerated")"
fi

if has sdk; then
  log "TypeScript SDK type check"
  ROOT="$(dirname "$SRC")"
  if ! command -v npx >/dev/null; then
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends nodejs npm >/dev/null
  fi
  echo "node: $(node --version)"
  (cd "$ROOT/sdk/api" && npx --yes -p typescript@5.9.3 tsc -p . --noEmit) | sed "s|$ROOT/||g" | tee "$RES/sdk-tsc.txt"
  [ "${PIPESTATUS[0]}" = 0 ] || exit 1
  echo "tsc: no errors"
  (cd "$ROOT/cli/shims/tauri" && npx --yes -p typescript@5.9.3 tsc -p . --noEmit) | sed "s|$ROOT/||g" | tee "$RES/shims-tsc.txt"
  [ "${PIPESTATUS[0]}" = 0 ] || exit 1
  echo "tauri shims tsc: no errors"
fi

if has cli-audit; then
  log "CLI boundaries, signed cache and frame fuzzer"
  A="$WORK/cli-audit"
  mkdir -p "$A"
  cmake -S "$SRC" -B "$A" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_FUZZ=OFF -DTUREEN_TRUSTED_KEYS=""
  cmake --build "$A" --target tureen tureen-release tureen-dev-runtime
  ctest --test-dir "$A" -R '^cli_' --output-on-failure
  clang++ -std=c++17 -fsanitize=fuzzer,address,undefined "$SRC/fuzz/fuzz_mcp_frame.cpp" -o "$A/fuzz_mcp_frame"
  "$A/fuzz_mcp_frame" -runs=5000
  K=$(mktemp -d "$WORK/cli-key-XXXXXX")
  minisign -G -W -p "$K/pub" -s "$K/sec"
  cmake -S "$SRC" -B "$A" -DTUREEN_TRUSTED_KEYS="$(sed -n 2p "$K/pub")"
  cmake --build "$A" --target tureen
  python3 "$SRC/tests/cli/signed_cache.py" "$A/tureen" "$A/tureen-release" "$K/sec"
fi

if has build; then
  log "release build (gcc)"
  mkdir -p "$WORK"
  build "$WORK/release" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DTUREEN_TRUSTED_KEYS=
  cp "$WORK/release.warnings.txt" "$RES/warnings-gcc.txt"
  log "Layer 0 hardening verifiers (compile commands and ELF)"
  python3 "$HERE/check_hardening.py" compile "$WORK/release" | tee "$RES/hardening-compile.txt"
  python3 "$HERE/check_hardening.py" elf "$WORK"/release/tureen-{hello,stream,bench,modules,dev-runtime,runtime} "$WORK/release/tureen" \
    | tee "$RES/hardening-elf.txt"
  echo "warnings: $(wc -l < "$RES/warnings-gcc.txt")"
  cat "$RES/warnings-gcc.txt"
  for app in hello stream bench modules dev-runtime runtime; do
    strip -o "$WORK/tureen-$app.stripped" "$WORK/release/tureen-$app"
    printf '%s %s %s\n' "tureen-$app" "$(stat -c %s "$WORK/release/tureen-$app")" \
      "$(stat -c %s "$WORK/tureen-$app.stripped")"
  done | tee "$RES/sizes.txt"
  strip -o "$WORK/tureen.stripped" "$WORK/release/tureen"
  printf '%s %s %s\n' tureen "$(stat -c %s "$WORK/release/tureen")" "$(stat -c %s "$WORK/tureen.stripped")" \
    | tee -a "$RES/sizes.txt"
fi

if has test; then
  log "unit tests (release)"
  (cd "$WORK/release" && ctest --output-on-failure) | sed "s|$WORK/|<work>/|g" | tee "$RES/tests-release.txt"
  "$WORK/release/test_modules" | grep -E "^(ok|FAIL) |cases," > "$RES/tests-modules.txt"
fi

if has sanitize; then
  log "ASan + UBSan build (clang) and tests"
  build "$WORK/asan" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_SANITIZE=ON
  cp "$WORK/asan.warnings.txt" "$RES/warnings-clang.txt"
  (cd "$WORK/asan" && ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 ctest --output-on-failure) \
    | sed "s|$WORK/|<work>/|g" | tee "$RES/tests-asan.txt"
fi

if has fuzz; then
  log "fuzzers (${FUZZ_SECONDS}s each)"
  cmake -S "$SRC" -B "$WORK/fuzz" -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_SANITIZE=ON -DTUREEN_FUZZ=ON -DTUREEN_APPS=OFF -DTUREEN_TESTS=ON -DTUREEN_PAL=none
  python3 "$HERE/fuzz_campaign.py" "$WORK/fuzz" "$RES" "$FUZZ_SECONDS"
fi

selftest() { # selftest <binary> <name> [env...]
  local bin="$1" name="$2"; shift 2
  local out="$WORK/selftest-$name.log" code=0
  # GUI=1: inside a D-Bus session with fake desktop services and a driver.
  local wrap=()
  [ "${GUI:-0}" = 1 ] && wrap=(dbus-run-session -- python3 "$HERE/gui_session.py")
  env TUREEN_SELFTEST=1 TUREEN_CONSOLE=1 "$@" timeout 900 xvfb-run -a -s "-screen 0 1280x800x24" \
    "${wrap[@]}" "$bin" ${GUI_ARGS:-} >"$out" 2>&1 || code=$?
  grep '^SELFTEST ' "$out" | sed 's/^SELFTEST //' > "$RES/selftest-$name.json" || true
  grep -v '^SELFTEST ' "$out" | sed "s|$SRC/||g; s|$WORK/||g" | tail -200 > "$RES/selftest-$name.log" || true
  python3 - "$RES/selftest-$name.json" "$name" "$code" <<'PY'
import json, sys
path, name, code = sys.argv[1], sys.argv[2], int(sys.argv[3])
try:
    r = json.load(open(path))
except Exception:
    print(f"{name}: exit {code}, no report"); sys.exit(1)
for c in r.get("results", []):
    print(f"  {'ok  ' if c['ok'] else 'FAIL'} {c['name']}" + ("" if c["ok"] else f": {c.get('error')}"))
print(f"{name}: exit {code}, ok={r.get('ok')}")
sys.exit(0 if code == 0 and r.get("ok") else 1)
PY
}

if has apps; then
  log "app self-tests (release)"
  fail=0
  selftest "$WORK/release/tureen-hello" hello || fail=1
  selftest "$WORK/release/tureen-stream" stream || fail=1
  selftest "$WORK/release/tureen-modules" modules || fail=1
  GUI=1 GUI_ARGS=tureen-desktop://open/42 selftest "$WORK/release/tureen-desktop" desktop || fail=1
  GUI=1 selftest "$WORK/release/tureen-todo" todo || fail=1
  GUI=1 selftest "$WORK/release/tureen-files" files || fail=1
  if [ -d "$WORK/asan" ]; then
    log "app self-tests (ASan + UBSan; leaks off: GTK and WebKit keep global caches)"
    selftest "$WORK/asan/tureen-hello" hello-asan ASAN_OPTIONS=detect_leaks=0 || fail=1
    selftest "$WORK/asan/tureen-stream" stream-asan ASAN_OPTIONS=detect_leaks=0 || fail=1
    selftest "$WORK/asan/tureen-modules" modules-asan ASAN_OPTIONS=detect_leaks=0 || fail=1
    GUI=1 GUI_ARGS=tureen-desktop://open/42 selftest "$WORK/asan/tureen-desktop" desktop-asan ASAN_OPTIONS=detect_leaks=0 || fail=1
    grep -hE "ERROR: AddressSanitizer|runtime error:" "$WORK"/selftest-*-asan.log > "$RES/asan-app-findings.txt" || true
    [ -s "$RES/asan-app-findings.txt" ] && { cat "$RES/asan-app-findings.txt"; fail=1; }
  fi
  [ "$fail" = 0 ] || exit 1
fi

if has safety; then
  log "C++ safety profile: Clang Layer 1 warnings and clang-tidy"
  python3 "$SRC/../scripts/check-unsafe-markers.py"
  python3 "$HERE/test_safety_report.py"
  [ "${SKIP_DEPS:-0}" = 1 ] || sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends clang-tidy >/dev/null
  clang-tidy --version
  S="$WORK/safety"
  cmake -S "$SRC" -B "$S" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_SAFETY_REPORT=ON -DTUREEN_TRUSTED_KEYS= >"$S.configure.log" 2>&1 || { cat "$S.configure.log"; exit 1; }
  cp "$S/tureen-hardening.txt" "$RES/safety-flags.txt"
  clang --version | head -1 | tee "$RES/safety-clang-version.txt"
  fail=0
  cmake --build "$S" -- -k 0 >"$S.build.log" 2>&1 || fail=1
  python3 "$HERE/safety_report.py" tidy-files "$S" "$SRC/.." > "$WORK/safety-tidy-files.txt"
  grep -q '[^[:space:]]' "$WORK/safety-tidy-files.txt" || exit 1
  tidy=(clang-tidy --config-file="$SRC/.clang-tidy" -p "$S" --quiet)
  # Verify profile selection outside runtime/ and the diagnostic gate together.
  probe=$(mktemp -d "$WORK/tidy-control.XXXXXX")
  mkdir -p "$probe/cli/src"
  printf 'long probe(void *p) { return reinterpret_cast<long>(p); }\n' > "$probe/cli/src/control.cpp"
  "${tidy[@]}" "$probe/cli/src/control.cpp" -- -std=c++17 > "$probe/control.log" 2>&1
  control_rc=0
  python3 "$HERE/safety_report.py" report "$probe" "$probe/control.log" > "$probe/result.txt" || control_rc=$?
  if [ "$control_rc" != 1 ] || ! grep -Fq 'Blocking: cli/src/control.cpp:' "$probe/result.txt" ||
     ! grep -Fq '[cppcoreguidelines-pro-type-reinterpret-cast]' "$probe/result.txt"; then
    echo 'Missing expected CLI clang-tidy diagnostic' >&2
    exit 1
  fi
  xargs -d '\n' -a "$WORK/safety-tidy-files.txt" -r -P "$(nproc)" -n 1 "${tidy[@]}" >"$S.tidy.log" 2>&1 || fail=1
  if [ "$fail" != 0 ]; then
    grep -hE 'error:|FAILED:' "$S.build.log" "$S.tidy.log" | head -40 || true
  fi
  python3 "$HERE/safety_report.py" report "$SRC/.." "$S.build.log" "$S.tidy.log" | tee "$RES/safety-report.txt" || fail=1
  [ "$fail" = 0 ] || exit 1
fi

if has tsan; then
  log "ThreadSanitizer build (clang): unit tests and GTK app self-tests"
  T="$WORK/tsan"
  # Newer kernels randomize mappings more than ThreadSanitizer supports.
  sudo sysctl -w vm.mmap_rnd_bits=28 >/dev/null 2>&1 || true
  cmake -S "$SRC" -B "$T" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_TSAN=ON -DTUREEN_TRUSTED_KEYS= >"$T.configure.log" 2>&1 || { cat "$T.configure.log"; exit 1; }
  cmake --build "$T" >"$T.build.log" 2>&1 || { tail -80 "$T.build.log"; exit 1; }
  # Suppressions cover uninstrumented system libraries only (see the file).
  tsan_opts="halt_on_error=1 exitcode=66 second_deadlock_stack=1 suppressions=$HERE/tsan.supp"
  # A separate positive control must trigger the detector under the same options.
  clang++ -std=c++17 -g -pthread -fsanitize=thread "$HERE/tsan_control.cpp" -o "$T/tsan-control"
  control_rc=0
  TSAN_OPTIONS="$tsan_opts" timeout 20 "$T/tsan-control" >"$RES/expected-lock-cycle.log" 2>&1 || control_rc=$?
  if [ "$control_rc" != 66 ] || ! grep -q 'WARNING: ThreadSanitizer: lock-order-inversion' "$RES/expected-lock-cycle.log"; then
    echo 'TSan did not detect the intentional lock-order inversion' >&2
    exit 1
  fi
  echo 'TSan positive control: intentional lock-order inversion detected'
  fail=0
  (cd "$T" && TSAN_OPTIONS="$tsan_opts" ctest --no-tests=error -V) >"$WORK/tests-tsan.log" 2>&1 || fail=1
  sed "s|$WORK/|<work>/|g" "$WORK/tests-tsan.log" > "$RES/tests-tsan.txt"
  tail -12 "$RES/tests-tsan.txt"
  logs=("$WORK/tests-tsan.log")
  for app in hello stream modules desktop todo files; do
    gui=0 args=''
    case "$app" in
      desktop) gui=1 args=tureen-desktop://open/42 ;;
      todo|files) gui=1 ;;
    esac
    # Keep GTK settings local to each disposable test session. The default
    # dconf backend races in its own qsort/free paths under the fake D-Bus
    # session. Release and ASan runs still exercise the system backend.
    settings=()
    if [ "$gui" = 1 ]; then settings=(GSETTINGS_BACKEND=memory); fi
    GUI="$gui" GUI_ARGS="$args" selftest "$T/tureen-$app" "$app-tsan" TSAN_OPTIONS="$tsan_opts" "${settings[@]}" || fail=1
    logs+=("$WORK/selftest-$app-tsan.log")
  done
  tsan_reports=$(grep -hE 'WARNING: ThreadSanitizer|FATAL: ThreadSanitizer|ThreadSanitizer:DEADLYSIGNAL' "${logs[@]}" | wc -l || true)
  echo "ThreadSanitizer reports (unit tests and GTK apps): $tsan_reports" | tee "$RES/tsan-summary.txt"
  for file in "${logs[@]}"; do cp "$file" "$RES/$(basename "$file" .log)-raw.log"; done
  [ "$fail" = 0 ] && [ "$tsan_reports" -eq 0 ] || exit 1
fi

if has sockets; then
  log "listening sockets of the stream, dev runtime and idle worker process trees"
  socket_bin="$WORK/release"
  if ! has build; then
    if has pairing; then socket_bin="$WORK/paired"; fi
    cmake -S "$SRC" -B "$socket_bin" -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build "$socket_bin" --target tureen-stream tureen tureen-dev-runtime
  fi
  python3 "$HERE/sockets.py" "$socket_bin/tureen-stream" | tee "$RES/sockets.txt"
  xrun python3 "$HERE/sockets.py" --dev-worker "$socket_bin/tureen" | tee -a "$RES/sockets.txt"
fi

if has bench; then
  log "IPC benchmark ($BENCH_RUNS runs)"
  # Results of an earlier run in $RES would be summarized with this one.
  find "$RES" -maxdepth 1 -name 'selftest-bench-*' -delete
  for i in $(seq 1 "$BENCH_RUNS"); do
    selftest "$WORK/release/tureen-bench" "bench-$i" >/dev/null || { cat "$WORK/selftest-bench-$i.log" | tail -20; exit 1; }
    echo "run $i done"
  done
  python3 "$HERE/bench_summary.py" "$RES" | tee "$RES/bench-summary.md"
fi
if has hardening-bench; then
  log "Layer 0 hardening cost: Release builds with TUREEN_HARDENING=ON and OFF, $BENCH_RUNS runs each"
  [ -x /usr/bin/time ] || \
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends time >/dev/null
  HB="$WORK/hb-results"
  rm -rf "$HB"
  # GNU time runs between xvfb-run and the app, so it measures the app alone.
  # selftest starts $WORK/hb-time.sh; HB_BIN and HB_TIME_OUT say what to run and where to write.
  cat > "$WORK/hb-time.sh" <<'WRAP'
#!/usr/bin/env bash
exec /usr/bin/time -v -o "$HB_TIME_OUT" "$HB_BIN" "$@"
WRAP
  chmod +x "$WORK/hb-time.sh"
  for k in on off; do
    mkdir -p "$HB/$k/bench"
    flag=ON; [ "$k" = on ] || flag=OFF
    BUILD_TARGETS="tureen-hello tureen-runtime tureen tureen-bench" \
      build "$WORK/hb-$k" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
        -DTUREEN_TRUSTED_KEYS= -DTUREEN_HARDENING=$flag
    cp "$WORK/hb-$k/tureen-hardening.txt" "$HB/$k/"
    for app in tureen-hello tureen-runtime tureen; do
      strip -o "$WORK/hb-$k/$app.stripped" "$WORK/hb-$k/$app"
      printf '%s %s\n' "$app" "$(stat -c %s "$WORK/hb-$k/$app.stripped")" >> "$HB/$k/sizes.txt"
    done
  done
  # Alternate the builds so slow drift of the host hits both the same way.
  for i in $(seq 1 "$BENCH_RUNS"); do
    for k in on off; do
      selftest "$WORK/hb-time.sh" "hb-$k-hello-$i" HB_BIN="$WORK/hb-$k/tureen-hello" \
          HB_TIME_OUT="$HB/$k/time-hello-$i.txt" >/dev/null \
        || { tail -20 "$WORK/selftest-hb-$k-hello-$i.log"; exit 1; }
      selftest "$WORK/hb-$k/tureen-bench" "hb-$k-bench-$i" >/dev/null \
        || { tail -20 "$WORK/selftest-hb-$k-bench-$i.log"; exit 1; }
      cp "$RES/selftest-hb-$k-bench-$i.json" "$HB/$k/bench/selftest-bench-$i.json"
    done
    echo "run $i done"
  done
  for k in on off; do python3 "$HERE/bench_summary.py" "$HB/$k/bench" > "$RES/hardening-bench-$k.md"; done
  {
    echo "nproc: $(nproc)"
    echo "kernel: $(uname -sr)"
    echo "gcc: $(gcc -dumpfullversion)"
    echo "date: $(date -u +%FT%TZ)"
  } > "$HB/host.txt"
  python3 "$HERE/hardening_cost.py" "$HB" "$HB/host.txt" | tee "$RES/hardening-cost.md"
fi
if has inspector; then
  log "inspector: build, runtime unit tests, shared API and WebKit UI"
  idir="$WORK/release"
  if ! has build; then
    idir="$WORK/inspect"
    cmake -S "$SRC" -B "$idir" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_FETCH_DEPS=OFF
    cmake --build "$idir" --target tureen tureen-dev-runtime test_runtime
  fi
  ctest --test-dir "$idir" --output-on-failure -R '^(runtime|cli_mcp)$' | tee "$RES/inspector-unit.txt"
  xrun dbus-run-session -- /usr/bin/python3 "$SRC/tests/cli/inspector.py" "$idir/tureen" | tee "$RES/inspector.txt"
  if ! has fuzz; then
    clang++ -std=c++17 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -I"$SRC/src/core" \
      "$SRC/fuzz/fuzz_source_map.cpp" "$SRC/src/core/json.cpp" -o "$idir/fuzz_source_map"
    mkdir -p "$WORK/inspect-corpus"
    "$idir/fuzz_source_map" -runs=5000 "$WORK/inspect-corpus" "$SRC/fuzz/corpus/source_map" 2>&1 | tee "$RES/inspector-fuzz.txt"
  fi
fi
if has devloop; then
  log "dev loop: live update latency and the scripted agent task (Xvfb)"
  if ! command -v npm >/dev/null; then
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends nodejs npm >/dev/null
  fi
  echo "node: $(node --version), npm: $(npm --version)"
  export TUREEN_DEV_RUNTIME="$WORK/release/tureen-dev-runtime"
  T="$WORK/release/tureen"
  DL="$WORK/devloop"; rm -rf "$DL"; mkdir -p "$DL"
  fail=0
  "$T" create "$DL/doctor-app" >/dev/null
  xrun "$T" doctor --project "$DL/doctor-app" | sed "s|$DL/||g; s|${XDG_RUNTIME_DIR:-/tmp}|<runtime-dir>|g" \
    | tee "$RES/doctor.txt" || true
  for mode in $DEVLOOP_MODES; do
    xrun python3 "$HERE/devloop_bench.py" "$T" "$DL" "$RES" --mode "$mode" >"$DL/bench-$mode.log" 2>&1 \
      || { echo "devloop $mode failed"; tail -40 "$DL/bench-$mode.log"; fail=1; }
    python3 -c "import json,sys; r=json.load(open(sys.argv[1])); print(sys.argv[2], 'css', r['css'], 'reload', r['reload'], 'manifest', r['manifest'])" \
      "$RES/devloop-$mode.json" "$mode" 2>/dev/null || true
  done
  for via in cli mcp; do
    xrun python3 "$HERE/agent_task.py" "$T" "$DL" "$RES" --via "$via" >"$DL/agent-$via.log" 2>&1 \
      || { echo "agent task via $via failed"; tail -40 "$DL/agent-$via.log"; fail=1; }
    cat "$DL/agent-$via.log" | grep -E '^\[' || true
  done
  # Session logs, for failures.
  for f in "${XDG_RUNTIME_DIR:-/tmp}"/tureen*/s_*.log /tmp/tureen-*/s_*.log; do
    [ -f "$f" ] && [ "$fail" = 1 ] && { echo "--- $f"; tail -30 "$f"; }
  done
  [ "$fail" = 0 ] || exit 1
fi
if has dist || has supply; then
  log "distribution: signed runtime store, tureen build, GC and storage (Xvfb)"
  K="$WORK/release-key"; rm -rf "$K"; mkdir -p "$K"
  minisign -G -W -f -p "$K/pub" -s "$K/sec" >/dev/null
  echo "minisign: $(minisign -v 2>&1 | head -1)"
  BUILD_TARGETS="tureen tureen-release tureen-runtime tureen-dev-runtime tureen-example-hello-sidecar" build "$WORK/dist" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
    -DTUREEN_TRUSTED_KEYS="$(sed -n 2p "$K/pub")"
  echo "warnings: $(wc -l < "$WORK/dist.warnings.txt")"
  # Phase 6: a second tureen-runtime with every module (ADR 0010).
  BUILD_TARGETS=tureen-runtime build "$WORK/dist-full" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
    -DTUREEN_RUNTIME_PROFILE=full -DTUREEN_CLI=OFF -DTUREEN_TESTS=OFF
  xrun python3 "$HERE/dist_check.py" --build "$WORK/dist" --src "$SRC" --work "$WORK/distcheck" --res "$RES" \
    --key "$K" --full-runtime "$WORK/dist-full/tureen-runtime" \
    --example-sidecar "$WORK/dist/tureen-example-hello-sidecar" 2>&1 | sed "s|$WORK/|<work>/|g" | tee "$RES/dist.txt"
  [ "${PIPESTATUS[0]}" = 0 ] || exit 1
  # Updates end to end: tureen publish, install, trial, commit and rollback.
  xrun python3 "$HERE/update_e2e.py" --tureen "$WORK/dist/tureen" --release "$WORK/dist/tureen-release" \
    --runtime "$WORK/dist-full/tureen-runtime" --profile full --key "$K" --notices "$SRC/NOTICES.txt" \
    --work "$WORK/update-e2e" 2>&1 | sed "s|$WORK/|<work>/|g" | tee "$RES/update-e2e.txt"
  [ "${PIPESTATUS[0]}" = 0 ] || exit 1
fi
if has dist; then
  strip -o "$WORK/storage-runtime" "$WORK/dist/tureen-runtime"
  python3 "$HERE/storage_bench.py" --tureen "$WORK/distcheck/cli/tureen" --release "$WORK/dist/tureen-release" \
    --runtime "$WORK/storage-runtime" --key "$K" --work "$WORK/storage" --res "$RES" 2>&1 \
    | sed "s|$WORK/|<work>/|g" | tee "$RES/storage.txt"
  [ "${PIPESTATUS[0]}" = 0 ] || exit 1
fi
if has packages; then
  sudo apt-get install -y -qq --no-install-recommends rpm rpm2cpio cpio nsis p7zip-full wixl msitools squashfs-tools curl >/dev/null
  if has paired-preview; then
    sudo apt-get install -y -qq --no-install-recommends libsecret-1-dev libqrcodegen-dev gnome-keyring >/dev/null
  fi
  P="$WORK/package-tests"; mkdir -p "$P"
  minisign -G -W -f -p "$P/pub" -s "$P/sec" >/dev/null
  export TUREEN_APPIMAGE_RUNTIME="$P/appimage-runtime"
  curl -fsSL --retry 2 -H "Accept: application/octet-stream" \
    https://api.github.com/repos/AppImage/type2-runtime/releases/assets/657374641 -o "$TUREEN_APPIMAGE_RUNTIME"
  echo "617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46  $TUREEN_APPIMAGE_RUNTIME" | sha256sum -c -
  export TUREEN_APPIMAGE_NOTICES="$P/AppImage-LICENSE.txt"
  curl -fsSL --retry 2 https://raw.githubusercontent.com/AppImage/type2-runtime/fedfad51acc2860b2916a1eef32ba4a500ff31ef/LICENSE \
    -o "$TUREEN_APPIMAGE_NOTICES"
  echo "aa154fc9070614bbe7921f89db11efd1dba7a1f3a41685958110e2230f9c0ca1  $TUREEN_APPIMAGE_NOTICES" | sha256sum -c -
  cmake -S "$SRC" -B "$P/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_PREVIEW_PROFILE=minimal \
    -DTUREEN_TRUSTED_KEYS="$(sed -n 2p "$P/pub")"
  cmake --build "$P/build" --target tureen-runtime tureen-release test_policy preview
  ctest --test-dir "$P/build" -R '^policy$' --output-on-failure
  for profile in standard full; do
    cmake -S "$SRC" -B "$P/build" -DTUREEN_PREVIEW_PROFILE="$profile"
    cmake --build "$P/build" --target preview
  done
  xrun python3 "$HERE/package_check.py" --build "$P/build" --key "$P/sec" | tee "$RES/packages.txt"
  if has paired-preview; then
    pair_home=$(mktemp -d)
    mkdir -m 700 "$pair_home/run"
    HOME="$pair_home" XDG_RUNTIME_DIR="$pair_home/run" XDG_DATA_HOME="$pair_home/data" \
      XDG_CONFIG_HOME="$pair_home/config" dbus-run-session -- bash -ec '
      printf "%s" temporary | gnome-keyring-daemon --unlock --components=secrets >/dev/null
      gnome-keyring-daemon --start --components=secrets >/dev/null
      exec xvfb-run -a python3 "$1" "$2"
    ' -- "$HERE/preview_pair_check.py" "$P/build/tureen-preview-minimal.tar.gz" | tee -a "$RES/packages.txt"
  fi
  # cli_store exercises the refusal path for a CLI without pinned keys.
  cmake -S "$SRC" -B "$P/build" -DTUREEN_TRUSTED_KEYS=
  cmake --build "$P/build" --target tureen tureen-release
  ctest --test-dir "$P/build" -R '^cli_store$' --output-on-failure
fi

if has worker; then
  log "loopback build worker"
  key=$(mktemp -d "$WORK/worker-key-XXXXXX")
  minisign -G -W -p "$key/pub" -s "$key/sec" >/dev/null
  cmake -S "$SRC" -B "$WORK/worker" -G Ninja -DTUREEN_PAL=none -DTUREEN_APPS=OFF -DTUREEN_TESTS=ON \
    -DTUREEN_TRUSTED_KEYS="$(sed -n 2p "$key/pub")"
  cmake --build "$WORK/worker" --target tureen tureen-release test_worker_job --parallel 2
  "$WORK/worker/test_worker_job"
  bash "$SRC/tests/cli/worker.sh" "$WORK/worker/tureen" "$WORK/worker/tureen-release" "$key" | tee "$RES/worker.txt"
fi

if has agenttests; then
  log "WebView test suites, failure evidence and ten independent hermetic replays"
  cmake -S "$SRC" -B "$WORK/release" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "$WORK/release" --target tureen tureen-dev-runtime test_replay
  ctest --test-dir "$WORK/release" --output-on-failure -R '^cli_replay_format$'
  if ! has fuzz; then
    cmake -S "$SRC" -B "$WORK/replay-fuzz" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
      -DTUREEN_PAL=none -DTUREEN_APPS=OFF -DTUREEN_CLI=OFF -DTUREEN_FETCH_DEPS=OFF -DTUREEN_UPDATER=OFF \
      -DTUREEN_SANITIZE=ON -DTUREEN_FUZZ=ON
    cmake --build "$WORK/replay-fuzz" --target fuzz_replay
    mkdir -p "$WORK/replay-corpus"
    "$WORK/replay-fuzz/fuzz_replay" -runs=1000 "$WORK/replay-corpus" "$SRC/fuzz/corpus/replay"
  fi
  TUREEN_DEV_RUNTIME="$WORK/release/tureen-dev-runtime" xrun /usr/bin/python3 "$SRC/tests/cli/test_runner.py" \
    "$WORK/release/tureen" "$SRC/apps" "$RES" | tee "$RES/agenttests.txt"
fi

if has pairing; then
  log "paired Linux previews (TLS 1.3, isolated desktop keyring)"
  cmake -S "$SRC" -B "$WORK/paired" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "$WORK/paired" --parallel 2 --target test_pairing tureen tureen-dev-runtime
  ctest --test-dir "$WORK/paired" -R "^pairing(_cli)?$" --output-on-failure
  cmake -S "$SRC" -B "$WORK/paired-fuzz" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_FUZZ=ON -DTUREEN_SANITIZE=ON -DTUREEN_CLI=OFF -DTUREEN_APPS=OFF -DTUREEN_PAL=none -DTUREEN_FETCH_DEPS=OFF
  cmake --build "$WORK/paired-fuzz" --parallel 2 --target fuzz_pairing
  mkdir -p "$WORK/pair-corpus"
  cp "$SRC/fuzz/corpus/pairing/offer" "$WORK/pair-corpus/"
  "$WORK/paired-fuzz/fuzz_pairing" -max_total_time=10 -max_len=1024 -print_final_stats=1 "$WORK/pair-corpus"
  PAIR_HOME=$(mktemp -d); chmod 700 "$PAIR_HOME"
  mkdir -m 700 "$PAIR_HOME/run"
  PAIR_RES="${PAIR_RES:-$RES/../pairing}"
  mkdir -p "$PAIR_RES"
  HOME="$PAIR_HOME" XDG_RUNTIME_DIR="$PAIR_HOME/run" XDG_DATA_HOME="$PAIR_HOME/data" \
    XDG_CONFIG_HOME="$PAIR_HOME/config" dbus-run-session -- bash -ec '
    printf "%s" temporary | gnome-keyring-daemon --unlock --components=secrets >/dev/null
    gnome-keyring-daemon --start --components=secrets >/dev/null
    exec xvfb-run -a python3 "$1" "$2/tureen" "$2/tureen-dev-runtime" "$3" "$4"
  ' -- "$HERE/pairing_bench.py" "$WORK/paired" "$BENCH_RUNS" "$PAIR_RES/linux-lifecycle.json" | tee "$RES/pairing.txt"
fi

if has compare; then
  log "packaged hello comparison (opt-in, isolated work directories)"
  export raw="$(realpath "$RES")" BENCH_RUNS
  if compgen -G "$raw/*.jsonl" >/dev/null; then
    echo "use a fresh result directory; refusing to mix observations" >&2; exit 1
  fi
  compare_dir="$SRC/../benchmarks/hello"
  python3 "$compare_dir/test_summary.py"
  { lscpu | grep -E '^(Model name|Architecture|CPU\(s\)):'; stat -f -c 'filesystem: %T' "$WORK"; } > "$raw/machine.txt"
  failed=0
  for host in ${COMPARE_HOSTS:-tureen tauri}; do
    export host work="$(mktemp -d "$WORK/hello-$host.XXXXXX")"
    bash "$compare_dir/build-linux.sh" || failed=1
  done
  python3 "$compare_dir/summary.py" "$raw" --runs "$BENCH_RUNS" > "$raw/summary.json"
  [ "$failed" = 0 ] || exit 1
fi

if has supply; then
  if [[ -n ${RELEASE_TAG:-} ]]; then
    : "${RELEASE_PUBLIC_KEY:?configure the release verification public key}"
    [[ $RELEASE_PUBLIC_KEY =~ ^RW[A-Za-z0-9+/]{54}$ ]] || { echo "invalid minisign public key"; exit 1; }
    cmake -S "$SRC" -B "$WORK/release" "-DTUREEN_TRUSTED_KEYS=$RELEASE_PUBLIC_KEY"
    cmake --build "$WORK/release" --target tureen
    rc=0
    TUREEN_HOME="$WORK/prod-store-check" "$WORK/release/tureen" runtime fetch --origin "$WORK/distcheck/origin" \
      --flavor release --no-lock --json >"$WORK/test-key-rejection.json" || rc=$?
    [[ $rc == 6 ]] && grep -q E_SIGNATURE "$WORK/test-key-rejection.json" || { echo "expected untrusted test signature"; exit 1; }
    echo "tag verification key rejects fixture: PASS" >> "$RES/supply.txt"
  else
    echo "tag verification key: NOT RUN (untagged)" >> "$RES/supply.txt"
  fi
  export RELEASE_OUT=${RELEASE_OUT:-$WORK/deliverables}
  WORK="$WORK" "$HERE/release_outputs.sh" linux
  echo "release output checks: PASS" >> "$RES/supply.txt"
  WORK="$WORK" /usr/bin/python3 "$HERE/test_supply.py"
  echo "supply regression tests: PASS" >> "$RES/supply.txt"
  WORK="$WORK" "$HERE/test_release_candidate.sh" | tee -a "$RES/supply.txt"
  echo "supply: PASS" | tee -a "$RES/supply.txt"
  trap - EXIT
fi

if has install; then
  log "CLI installers and package recipes against the rehearsed release candidate"
  WORK="$WORK" RES="$RES" "$HERE/test_install.sh"
fi

if has mcp || has mcpclients; then
  B="$WORK/release"
  cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build "$B" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}" --target tureen
  if [ "${SKIP_DEPS:-0}" != 1 ]; then
    sudo apt-get install -y -qq python3-venv >/dev/null
    if has mcpclients && ! command -v go >/dev/null; then sudo apt-get install -y -qq golang-go >/dev/null; fi
  fi
  mcp_venv=$(mktemp -d "$WORK/mcp-venv-XXXXXX")
  python3 -m venv "$mcp_venv"
  "$mcp_venv/bin/pip" install --disable-pip-version-check --only-binary=:all: --require-hashes -r "$HERE/mcp-requirements.txt"
fi

if has mcpclients; then
  log "Independent MCP SDKs: negotiation, tool catalog and structured result"
  "$mcp_venv/bin/python" "$HERE/mcp_clients.py" "$B/tureen" | tee "$RES/mcp-clients.json"
fi

if has mcp; then
  log "Phase 8 MCP locks and local agent acceptance"
  cmake --build "$B" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}" --target tureen-dev-runtime test_device_lock
  MCP_SCHEMA_REPORT="$RES/mcp-schema-budget.json" ctest --test-dir "$B" --output-on-failure -R '^(device_lock|cli_mcp|cli_create)$'
  F="$WORK/mcp-fuzz"
  cmake -S "$SRC" -B "$F" -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DTUREEN_PAL=none -DTUREEN_APPS=OFF -DTUREEN_CLI=OFF -DTUREEN_FETCH_DEPS=OFF \
    -DTUREEN_FUZZ=ON -DTUREEN_SANITIZE=ON
  cmake --build "$F" --parallel 2 --target fuzz_mcp fuzz_mcp_frame
  "$F/fuzz_mcp_frame" -runs=5000 >"$RES/mcp-frame-fuzz.txt" 2>&1 || { cat "$RES/mcp-frame-fuzz.txt"; exit 1; }
  mkdir -p "$WORK/mcp-corpus"
  "$F/fuzz_mcp" -runs=1000 -max_len=2048 "$WORK/mcp-corpus" "$SRC/fuzz/corpus/mcp" \
    >"$RES/mcp-fuzz.txt" 2>&1 || { cat "$RES/mcp-fuzz.txt"; exit 1; }
  export TUREEN_DEV_RUNTIME="$B/tureen-dev-runtime"
  taskdir=$(mktemp -d "$WORK/mcp-task-XXXXXX")
  failed=0
  for via in cli mcp; do
    xrun python3 "$HERE/agent_task.py" "$B/tureen" "$taskdir" "$RES" --via "$via" || failed=1
  done
  xrun "$mcp_venv/bin/python" "$HERE/mcp_client.py" "$B/tureen" "$taskdir" | tee "$RES/mcp-sdk.json"
  [ "$failed" = 0 ] || exit 1
fi

log "done"
