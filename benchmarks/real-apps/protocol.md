# Linux real-app comparison protocol

Registered on 2026-12-11, before any measurement of these apps. Use the
[benchmark methodology](../../specs/BENCHMARK_METHODOLOGY.md) and the
rules of the [hello protocol](../hello/protocol.md) unless this file says
otherwise. The hello comparison measures host overhead with an empty page;
this one builds and runs real open-source Tauri v2 applications.

## Applications

Each app is fetched from its upstream repository at the pinned commit. No
upstream source is copied into this repository.

| App | Upstream | Commit | License | Why |
|---|---|---|---|---|
| Pomotroid | [Splode/pomotroid](https://github.com/Splode/pomotroid) | `dda06e6bf412bebe5ef8668a4357c52d974dc874` | MIT | SvelteKit frontend; Rust timer, SQLite, audio, tray, global shortcuts, WebSocket server |
| Floral Notepaper | [Achilng/floral-notepaper](https://github.com/Achilng/floral-notepaper) | `8b624e0b1dc38ea66d0fcea83fd4e3117d63d8c3` | MIT | React notes app; Rust file storage, keyring, HTTP, tray, shortcuts |
| CC Switch | [farion1231/cc-switch](https://github.com/farion1231/cc-switch) | `deb12b5c61ff2117f97dd0325ebcefa824063240` | MIT | Large React app; large Rust backend with SQLite, HTTP proxy and config management |

Selection: Tauri v2, permissive license file at the pinned commit, a
published release and active maintenance. Line counts and command counts
are recorded from the pinned trees by `inventory.py`.

## Hosts

- **Tauri default:** the upstream configuration. Build with the
  project's own Tauri CLI from its lockfile:
  `tauri build --bundles deb` for release, and
  `tauri build --debug --no-bundle` for the debug build. This is not
  `tauri dev`; it compiles the same debug profile without a dev server.
- **Tauri optimized:** the same project with opt-level `z`, LTO,
  stripping, panic abort and one codegen unit set through Cargo
  environment variables. Release package, executable, idle memory and
  first paint only. No debug build and no edit series. A build failure
  is reported as missing, not as a Tureen win.
- **Tureen:** a port of the app (see below) packaged with
  `tureen build --format deb --profile full` and a prebuilt `full`
  runtime from a signed local origin. Nothing is compiled. The `full`
  profile is required because `store`, `log` and `tray` are not in the
  `standard` profile.

Only apps with a port get a Tureen column. An app without a port is a
Tauri-only measurement and supports no comparison.

## Ports

A port lives under `benchmarks/real-apps/<app>/` as an overlay and patch
applied to the pinned upstream checkout, with the upstream license notice.
The frontend lockfile is unchanged, so `node_modules` is the same for
both hosts. Every upstream feature that the port drops, stubs or
implements differently is listed in the result report. A gate result
from a port with gaps is labeled **partial port**. It describes that
port, not the upstream app, and cannot support a claim about the
upstream app as a whole.

## Instrumentation

Both hosts load the same page script, `benchmarks/hello/web/measure.js`,
from the app's public directory, added to the app's HTML entry. Tauri
builds get one added command, `record` in a `bench` module, that prints
the mark to stdout. Tureen prints the console mark with `TUREEN_CONSOLE=1`. These
edits are applied before the first build of every host.

## Metrics

Single observations unless marked as a series. A series is 30 samples
after one excluded warm-up.

| Metric | Definition |
|---|---|
| Dependency install | `npm ci` or `pnpm install --frozen-lockfile` time and `node_modules` size, reported separately for each run |
| Cold debug build (Tauri) | `tauri build --debug --no-bundle` with dependencies downloaded and an empty `target/` |
| Cold release package | Tauri: `tauri build --bundles deb` with an empty `target/`. Tureen: `tureen build` with an empty project output and a populated store. Both run the frontend build |
| Incremental release package (series) | Append one comment to the registered frontend file, then run the same package command. Default Tauri and Tureen only |
| Debug `target/` | `du` of `target/` after the debug build |
| Release `target/` | `du` of `target/` after the release build, measured after the debug output is deleted |
| Project footprint | Project tree without `node_modules` and `target/`, after the release build, plus the debug and release `target/` sizes. Tureen: project tree without `node_modules` after its build |
| Global tools | Cargo home and rustup home for Tauri; the Tureen store and CLI for Tureen. Reported separately, not added to the project footprint |
| Package | `.deb` bytes, extracted tree (apparent and allocated) and executable bytes |
| First paint (series) | Page-reported first contentful paint relative to process launch, first and warm launch of each pair |
| Idle memory (series) | PSS and RSS of the whole process tree ten seconds after load, on the warm launch |

`du` reports both apparent and allocated bytes. The debug output is
deleted after it is measured so that each app fits on one disposable
machine; the two sizes are measured separately and added. The project
footprint is not compared with a ten-project total from the hello report.

## Execution rules

- One app per disposable machine. Request the whole machine and record
  CPU, memory, disk, filesystem, OS, kernel, GCC, GTK, WebKitGTK, Node,
  npm or pnpm, rustup, rustc, Cargo, Tauri CLI and Tureen versions.
- Rust is the version pinned by the app's `rust-toolchain.toml`, else
  1.100.1. Node is 22.x LTS for every app, checked by SHA-256.
- Downloads (`npm ci`, `cargo fetch`, runtime fetch) happen before timing.
  Timed builds and launches run without network (`unshare --net`) and
  with `CARGO_NET_OFFLINE=true`. A build step that needs the network
  then fails, and the failure is reported.
- An upstream setting that needs a secret, such as
  `bundle.createUpdaterArtifacts` without a signing key, is turned off
  with `tauri build --config` and reported.
- Launches run under Xvfb in a private D-Bus session, the same for every
  host.
- Caches are not dropped. First launches are labeled uncontrolled, not cold.
- Use a fresh result directory per run. Never pool samples across runs.
- A missing observation is reported as missing, never as zero.

## Thresholds and claims

`medianRatio` is Tureen divided by the named Tauri profile. Bootstrap 95%
intervals use 10,000 resamples of the difference of medians (Tureen minus
Tauri, seed 10).

| Metric | Gate (Tureen / Tauri) |
|---|---|
| `.deb` bytes | ≤ 1.10 against default and optimized |
| Idle PSS | ≤ 1.10 against default and optimized |
| Project footprint, allocated | ≤ 0.20 against default |
| Incremental release package | Tureen is faster only if the ratio is ≤ 0.50 and the interval excludes zero |
| First paint, startup, cold builds | Descriptive; no threshold |

A gate is evaluated only when both series are complete. "Not met" with
missing data means no evidence, not a measured loss. Where Tureen is
slower or larger, the report says so in the summary. No statement in the
report goes beyond these Linux observations of these pinned apps.
