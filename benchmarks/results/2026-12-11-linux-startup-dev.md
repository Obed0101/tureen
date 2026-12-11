# Linux start-up: development note (2026-12-11)

**This is not a protocol run.** It is an informal check made while looking
for start-up gains in the Linux PAL. It does not replace the
[registered comparison](2026-12-10-tureen-vs-tauri-linux.md) and does not
feed any product gate. The official rerun under the
[hello protocol](../hello/protocol.md) is separate.

## Setup

One disposable builder: Debian 13, Linux 6.18, x86-64, 4 vCPU (AMD EPYC),
7,964 MiB RAM, GCC 14.2.0, GTK 3.24.49, WebKitGTK 2.54.3 under Xvfb. The
builder had no `/dev/dri` device.

All variants were built on that machine in the same job:

- `main`: Tureen at the `main` commit that includes the
  [idle-memory change](2026-12-11-linux-idle-memory-dev.md).
- `early-load`: `main` plus a candidate change (below).
- Tauri 2.13.0 (wry 0.58.2): a release build of
  [`benchmarks/hello/src-tauri`](../hello/src-tauri/) with the default
  profile, `cargo tauri build --bundles deb -- --locked`.

Each Tureen variant used the minimal release runtime and `tureen build` with
the [benchmark `tureen.json`](../hello/tureen.json). Launches called the
`launch()` function of [`launch.py`](../hello/launch.py) directly, under the
same isolation as [`measure.py`](../hello/measure.py) (no network, fresh
`HOME`, `xvfb-run`). Variants were interleaved round by round, one warm-up
round was excluded, and each round took one first and one warm launch per
variant. FCP is the page-reported first-contentful-paint relative to
process launch. Every launch had three processes.

## Results

Median (min–max) of 30 samples, in milliseconds.

| Variant | First launch | Warm launch | Warm p95 |
|---|---:|---:|---:|
| Tauri 2.13.0 | 260.44 (235.51–285.28) | 249.78 (226.11–272.61) | 272.00 |
| Tureen `main` | 171.69 (150.93–207.58) | **128.31** (115.49–138.06) | 137.92 |
| Tureen `early-load` | 170.59 (150.18–238.10) | 128.19 (116.50–149.48) | 149.10 |

Tauri / Tureen `main` median: 1.52 for the first launch and 1.95 for the
warm launch. This builder was slower than the one in the idle-memory note,
so absolute times differ from that note.

`early-load` minus `main`, difference of medians with a 95 % bootstrap
interval (5,000 resamples): first launch −1.1 ms (−10.6 to +8.1), warm
launch −0.1 ms (−4.4 to +5.8). **No measurable effect.**

## Where the time goes

Ten launches of `main` with temporary time stamps in the UI process
(medians, milliseconds since launch; this build was not used for the table
above):

| Point | Time |
|---|---:|
| `main()` entered (process start and dynamic linking) | 27.5 |
| Configuration read, `gtk_init` done | 34.4 |
| Default WebKit context | 37.3 |
| `webkit_web_view_new` returned | 56.3 |
| Window shown | 57.3 |
| `webkit_web_view_load_uri` returned | 86.6 |
| Navigation started (web process ready) | 114.2 |
| First-contentful-paint | 119.8 |

Tureen's own work between `main()` and the window (configuration, the
package reader and the scheme handler) took less than 1 ms. The rest is
GTK, WebKitGTK and process start. Tureen and Tauri load the same number of
shared libraries (155) and start the same three processes.

Without a session bus in the environment, D-Bus autolaunch ran
`dbus-launch` three times in the Tureen UI process and four times in the
Tauri one, and GTK started the accessibility bus. A desktop session has a
session bus, so this cost is specific to the test environment; nothing was
changed for it.

## Candidate measured and not adopted

`early-load` started the navigation before building and showing the
toplevel window, so that the web process could start while GTK built the
window. `webkit_web_view_load_uri` blocks the UI thread for about 30 ms while
it starts the auxiliary processes, and the web process then needs about
28 ms before navigation starts, in both orders. The overlap saved nothing
(see above), so the change was dropped.

## Boundaries

- One machine, one WebKitGTK version, no GPU, X11 only.
- **UNVERIFIED:** machines with a GPU render node, Wayland, and desktop
  sessions with a session bus.
- No integrity check, CSP or isolation setting was changed for this note.
