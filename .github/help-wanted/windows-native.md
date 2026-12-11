---
title: "Help wanted: run the WebView2 apps on a real Windows host"
labels: "help wanted, needs-hardware, platform/windows"
---

The Windows runtime builds with `cl.exe`, and its unit tests and the
`hello` and `stream` self-tests pass on a GitHub-hosted Windows Server 2022
runner ([results](../../runtime/RESULTS.md#windows-native-hosted-runner)).
It has not run on a Windows 10 or 11 desktop yet. This task checks that the
reference apps run there, that release builds keep the WebView2 inspector
disabled, and which processes and sockets an app creates.

## What you need

- Windows 10 or 11, x64, with the WebView2 Runtime (preinstalled on current
  Windows 11 and on updated Windows 10).
- Visual Studio 2022 or its Build Tools with the "Desktop development with
  C++" workload (includes CMake and Ninja), Git for Windows and Python 3.
- About 30 minutes. A virtual machine is fine; say so in the report.

## Commands

Open **x64 Native Tools Command Prompt for VS 2022**, run `bash` (Git
Bash) and stay in that shell. These steps mirror the `windows` job in
[runtime.yml](../workflows/runtime.yml).

```sh
git clone https://github.com/Obed0101/tureen.git && cd tureen
python - <<'PY'
import io, os, urllib.request, zipfile
ver = "1.0.4370.26"  # the SDK version of the cross-build evidence
url = f"https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/{ver}/microsoft.web.webview2.{ver}.nupkg"
z = zipfile.ZipFile(io.BytesIO(urllib.request.urlopen(url).read()))
os.makedirs("wv2", exist_ok=True)
for name, dest in [("build/native/include/WebView2.h", "WebView2.h"),
                   ("build/native/x64/WebView2LoaderStatic.lib", "WebView2LoaderStatic.lib")]:
    open(f"wv2/{dest}", "wb").write(z.read(name))
PY
mkdir -p evidence
cmake -S runtime -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTUREEN_PAL=win \
  -DTUREEN_WEBVIEW2_DIR="$(pwd -W)/wv2" -DTUREEN_WV2_STATIC=ON 2>&1 | tee evidence/configure.txt
cmake --build build 2>&1 | tee evidence/build.txt
ctest --test-dir build --output-on-failure 2>&1 | tee evidence/tests.txt
for app in hello stream modules; do
  TUREEN_SELFTEST=1 ./build/tureen-$app.exe | tee evidence/selftest-$app.log
done
```

Each self-test prints one line that starts with `SELFTEST {` and has
`"ok":true` when every check passed.

### Inspector setting

Release apps must not open the WebView2 developer tools. Start
`./build/tureen-hello.exe` without `TUREEN_SELFTEST`, then in its window
press F12 and Ctrl+Shift+I and right-click the page. Record whether
developer tools or an **Inspect** menu item appeared (expected: neither).

### Processes and sockets

With `tureen-hello.exe` still open, run this in a second PowerShell window:

```powershell
$root = (Get-Process tureen-hello).Id
$all = Get-CimInstance Win32_Process
$tree = @($root); do { $n = $tree.Count
  $tree = @($tree + ($all | Where-Object { $tree -contains $_.ParentProcessId } | ForEach-Object ProcessId)) | Sort-Object -Unique
} while ($tree.Count -ne $n)
$all | Where-Object { $tree -contains $_.ProcessId } |
  Select-Object ProcessId, ParentProcessId, Name, WorkingSetSize | Format-Table | Out-File processes.txt
Get-NetTCPConnection -State Listen | Where-Object { $tree -contains $_.OwningProcess } | Out-File -Append processes.txt
Get-NetUDPEndpoint | Where-Object { $tree -contains $_.OwningProcess } | Out-File -Append processes.txt
```

Close the window, wait five seconds and check that no process from the
list is left: `Get-Process -Id $tree -ErrorAction SilentlyContinue`
should print nothing. Note the result.

## Expected evidence

- `evidence/tests.txt`: all unit test suites pass.
- `evidence/selftest-{hello,stream,modules}.log`: one `SELFTEST` line each
  with `"ok":true`. The `modules` app has not been tested on Windows before;
  a failure there is useful evidence too.
- Inspector: no developer tools and no **Inspect** item in the release app.
- `processes.txt`: the process tree (expect `msedgewebview2.exe`
  children), **no** TCP listeners and no UDP endpoints, and no process left
  after the window closes.
- Windows version and build (`winver`), CPU architecture, WebView2 Runtime
  version (Settings → Apps), compiler version from `evidence/configure.txt`,
  and whether the machine is a VM.

## Where to put it

Open an issue with the **Platform test result** form and attach the files.
Before you attach them, remove user names, host names, local paths and
serial numbers. If you want to submit them yourself, open a pull request
that adds them under `runtime/results/windows/` and updates the Windows
section of [RESULTS](../../runtime/RESULTS.md); a maintainer reviews the
**VERIFIED** marking.

Also useful: the desktop services of the standard modules (dialogs,
clipboard, menus, tray, file drops, notification balloons) passed automated
tests on a hosted runner but have not been used by a person on Windows.
Out of scope: `process` and the updater are **not implemented** on Windows.
