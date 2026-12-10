#!/usr/bin/env bash
# Isolated stores, disposable identities and a signed fixture runtime.
set -euo pipefail
T=$1 R=$2 K=$3
w=$(mktemp -d)
pid=
trap 'if [[ -n $pid ]]; then kill "$pid" 2>/dev/null || :; wait "$pid" || :; fi; rm -rf "$w"' EXIT
cd "$w"
for who in client worker; do
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 1 \
    -subj "/CN=$who" -keyout "$who.key" -out "$who.crt" 2>/dev/null
done
pin() { openssl x509 -in "$1.crt" -pubkey -noout | openssl pkey -pubin -outform DER | sha256sum | cut -d' ' -f1; }
id=wrk_$(pin worker)
port=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')
export TUREEN_HOME="$w/client-store" TUREEN_WORKER_CERT="$w/client.crt" TUREEN_WORKER_KEY="$w/client.key"
mkdir -p "$TUREEN_HOME/workers" app
printf '{"address":"127.0.0.1","port":"%s"}\n' "$port" >"$TUREEN_HOME/workers/$id.json"
echo '{"app":{"id":"dev.tureen.worker","version":"1.0.0"},"frontend":{"buildCommand":"exit 23"}}' >app/tureen.json
echo test >app/index.html
cp /bin/true tureen-runtime
manifest=$("$R" runtime --version "$("$T" version | cut -d' ' -f2)" --target linux-x64 --flavor release --out "$w/origin" "$w/tureen-runtime")
minisign -S -s "$K/sec" -m "$manifest"
for store in client-store worker-store; do
  TUREEN_HOME="$w/$store" "$T" cache import "$w/origin" >/dev/null
done
build=("$T" build --json --target linux-x64 --project "$w/app" --offline --skip-frontend)
"${build[@]}" --out "$w/local" >local.json
start() {
  TUREEN_HOME="$w/worker-store" TUREEN_WORKER_CERT="$w/worker.crt" TUREEN_WORKER_KEY="$w/worker.key" \
    "$T" worker serve --project-id "$1" --peer "$2" --port "$port" "${@:3}" >worker.log 2>&1 &
  pid=$!
  for i in {1..80}; do
    ss -ltnH "sport = :$port" | grep -q . && return 0
    kill -0 "$pid" || { cat worker.log; return 1; }
    sleep .1
  done
  return 1
}
bound() { ss -ltnH "sport = :$port" | awk '{print $4}'; }
stop() { kill "$pid"; wait "$pid" || :; pid=; [[ -z $(bound) ]]; }
remote=("${build[@]}" --worker "$id" --out "$w/remote")
for ip in 0.0.0.0 192.0.2.1; do
  if timeout 4 "$T" worker serve --project-id dev.tureen.worker --peer "$(pin client)" \
      --port "$port" --listen "$ip" >denied.log 2>&1; then exit 1; fi
  grep -q 'requires --allow-non-loopback' denied.log
  [[ -z $(bound) ]]
done
start dev.tureen.worker "$(pin client)" --listen 0.0.0.0 --allow-non-loopback
[[ $(bound) == "0.0.0.0:$port" ]]
stop
start dev.tureen.worker "$(pin client)" --listen 127.0.0.2
[[ $(bound) == "127.0.0.2:$port" ]]
stop
start dev.tureen.worker "$(pin client)"
[[ $(bound) == "127.0.0.1:$port" ]]
"${remote[@]}" >first.json || { cat first.json worker.log; exit 1; }
cmp local/* remote/*
"${remote[@]}" >second.json
python3 -c 'import json; assert json.load(open("first.json"))["uploaded"] == 3; assert json.load(open("second.json"))["uploaded"] == 0'
if "${remote[@]}" --sign; then exit 1; fi
stop
start dev.tureen.other "$(pin client)"
if "${remote[@]}"; then exit 1; fi
stop
start dev.tureen.worker "$(pin worker)"
if "${remote[@]}"; then exit 1; fi
stop
start dev.tureen.worker "$(pin client)" --sign-command "minisign -S -s '$K/sec' -m"
"${remote[@]}" --sign >signed.json &
build_pid=$!
for i in {1..200}; do
  pending=$(find "$w/worker-store/tmp" -name sign-request -print -quit)
  [[ -n $pending ]] && break
  sleep .1
done
[[ -n $pending ]]
[[ $(bound) == "127.0.0.1:$port" ]]
job=$(basename "$(dirname "$pending")")
printf 'sign\n' | TUREEN_HOME="$w/worker-store" script -qe -c "'$T' worker approve '$job'" /dev/null
wait "$build_pid"
mkdir signed
tar -xzf remote/*.tar.gz -C signed
sig=$(find signed -name '*.minisig')
minisign -V -p "$K/pub" -m "${sig%.minisig}" -x "$sig"
grep -q '"signed":true' signed.json
grep -q '"event":"sign-approved"' "$w/worker-store/worker-audit.jsonl"
stop
echo 'PASS: worker default and active job loopback only; non-loopback denied without opt-in; opted-in bind closed on stop'
echo 'PASS: byte-identical archive, cold/warm uploads 3/0, sign/project/peer denials, approved signature verified'
