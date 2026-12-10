#!/usr/bin/env bash
# Run only on a disposable Linux builder, from runtime/ci/linux.sh.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
src="$here/../../runtime"
mkdir -p "$work" "$raw"
cd "$work"
case "$host" in
tureen)
  mkdir -p bin key
  minisign -G -W -p key/pub -s key/sec
  cmake -S "$src" -B native -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTUREEN_TESTS=OFF -DTUREEN_TRUSTED_KEYS="$(sed -n '2p' key/pub)"
  cmake --build native -j "${CARGO_BUILD_JOBS:-2}" --target tureen tureen-runtime tureen-release
  strip -o bin/tureen native/tureen
  strip -o bin/tureen-runtime native/tureen-runtime
  cp "$src/NOTICES.txt" bin/THIRD_PARTY_NOTICES.txt
  bin/tureen version --json > "$raw/tureen-version.json"
  version="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["version"])' "$raw/tureen-version.json")"
  manifest="$(native/tureen-release runtime --version "$version" --target linux-x64 --profile minimal \
    --flavor release --out "$work/origin" bin/tureen-runtime bin/THIRD_PARTY_NOTICES.txt)"
  minisign -S -s key/sec -m "$manifest" -t 'hello benchmark runtime'
  # No compiler (or shell) is installed in this fresh root. Only copy the
  # CLI and its dynamic loader/libraries. Run unprivileged inside the root.
  jail="$work/client"; mkdir -p "$jail"/{bin,app}
  cp bin/tureen "$jail/bin/"
  ldd bin/tureen | awk '/=> \// {print $3} /^[[:space:]]*\// {print $1}' | while read -r lib; do
    cp -L --parents "$lib" "$jail"
  done
  mkdir -p "$jail/store"
  cp -r origin "$jail/"; cp -r "$here"/{web,tureen.json} "$jail/app/"
  sudo env TUREEN_HOME=/store chroot --userspec="$(id -u):$(id -g)" "$jail" /bin/tureen \
    build --project /app --origin /origin --json > "$raw/compilerless.json"
  ;;
tauri)
  if [ -n "${BENCH_CARGO_LOCK:-}" ]; then cp "$BENCH_CARGO_LOCK" "$raw/Cargo.lock"; fi
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends libayatana-appindicator3-dev librsvg2-dev
  export CARGO_HOME="$work/cargo" RUSTUP_HOME="$work/rustup"
  mkdir -p "$CARGO_HOME/bin"
  url='https://static.rust-lang.org/rustup/archive/1.28.2/x86_64-unknown-linux-gnu/rustup-init'
  curl -fsSLo rustup-init "$url"
  echo '20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c  rustup-init' | sha256sum -c -
  chmod +x rustup-init
  ./rustup-init -y --no-modify-path --profile minimal --default-toolchain 1.100.1
  export PATH="$CARGO_HOME/bin:$PATH"
  curl -fsSLo cli.tgz 'https://github.com/tauri-apps/tauri/releases/download/tauri-cli-v2.13.0/cargo-tauri-x86_64-unknown-linux-gnu.tgz'
  echo 'b1c20ce3911604d27a61b7c7db67bf621e316c6e9d75f52c4b77d78c7069d42a  cli.tgz' | sha256sum -c -
  tar xf cli.tgz -C "$CARGO_HOME/bin" cargo-tauri
  { rustc -V; cargo -V; cargo tauri --version; } > "$raw/tauri-versions.txt"
  ;;
*) exit 2;;
esac
python3 "$here/measure.py"
