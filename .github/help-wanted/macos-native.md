---
title: "Help wanted: build and run the macOS WKWebView runtime"
labels: "help wanted, needs-hardware, platform/macos"
---

The AppKit and WKWebView platform layer (`runtime/src/pal/macos/`) builds
and passes its unit tests and the `hello` and `stream` self-tests on a
GitHub-hosted macOS 15 runner ([results](../../runtime/RESULTS.md#macos)).
It has not run on a user's Mac yet. A run on real hardware, with the
inspector and socket checks below, is the missing evidence.

## What you need

- A Mac with Apple silicon or Intel, macOS 13 or later.
- Xcode or the Command Line Tools (`xcode-select --install`), Git and
  CMake (for example `brew install cmake`). OpenSSL 3 is optional; without
  it the updater module is left out.
- About 20 minutes.

## Commands

```sh
git clone https://github.com/Obed0101/tureen.git && cd tureen
mkdir -p evidence
cmake -S runtime -B build -DCMAKE_BUILD_TYPE=Release 2>&1 | tee evidence/configure.txt
cmake --build build -j 4 2>&1 | tee evidence/build.txt
ctest --test-dir build --output-on-failure 2>&1 | tee evidence/tests.txt
for app in hello stream modules; do
  TUREEN_SELFTEST=1 ./build/tureen-$app | tee evidence/selftest-$app.log
done
```

Each self-test prints one line that starts with `SELFTEST {` and has
`"ok":true` when every check passed.

### Inspector and sockets

Start `./build/tureen-hello` without `TUREEN_SELFTEST`. Right-click the
page and record whether an **Inspect Element** item appears (expected: no,
release apps keep inspection off). With the window open, in a second
terminal:

```sh
{ ps -ax -o pid,ppid,rss,comm | grep -e tureen-hello -e com.apple.WebKit | grep -v grep
  lsof -nP -a -p "$(pgrep -x tureen-hello)" -i
} > evidence/processes.txt
```

`lsof` lists the app's own sockets. WebKit's helper processes are started
by the system, not by the app; record them as listed by `ps`.

## Expected evidence

- `evidence/build.txt` with zero warnings, or the first error.
- `evidence/tests.txt`: all unit test suites pass.
- `evidence/selftest-{hello,stream,modules}.log`: one `SELFTEST` line each
  with `"ok":true`.
- Inspector: no **Inspect Element** item in the release app.
- `evidence/processes.txt`: no listening TCP socket and no UDP socket owned
  by the app.
- macOS version, chip, Xcode or Command Line Tools version
  (`xcodebuild -version` or `clang --version`) and CMake version.

## Where to put it

Open an issue with the **Platform test result** form and attach the files.
Before you attach them, remove user names, host names, local paths and
serial numbers. To submit them yourself, open a pull request that adds them
under `runtime/results/macos/` and updates the macOS section of
[RESULTS](../../runtime/RESULTS.md). Fixes for build errors are welcome in
a separate pull request.

Also useful: the desktop services of the standard modules (dialogs,
clipboard, menus, tray, drops, notifications from an `.app` bundle) passed
automated tests on a hosted runner but have not been used by a person on a
Mac. Out of scope: the updater, which is Linux only.
