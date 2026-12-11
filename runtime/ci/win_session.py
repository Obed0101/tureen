#!/usr/bin/env python3
"""Desktop session for the Phase 6 self-test of the `desktop` app on Windows.

    python win_session.py <tureen-desktop.exe> [app args...]

The Windows counterpart of gui_session.py, with fewer services:
  - an HTTP server on 127.0.0.1:47811 for http.fetch;
  - a driver that answers the page's test.log({drive: {...}}) requests:
    keys go to the window with the given title through SendInput, the
    notification and tray actions post the callback message that the
    taskbar would send to the app's hidden "TureenTray" window.
There is no test browser, no notification reader and no tray host that
lists the menu: the page reports those checks as skipped.

Files for the page go to %TMP%\\tureen-desktop (its fs scope); files the
user "picks" in dialogs are in %TMP%\\tureen-outside. Exit code: the app's.
"""
import ctypes
import ctypes.wintypes as wt
import http.server
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

PORT = 47811
# The long form: %TEMP% may hold an 8.3 name ("RUNNER~1"), dialogs return long ones.
ROOT = os.path.realpath(tempfile.mkdtemp(prefix="tureen-win-"))
TMP = os.path.join(ROOT, "tmp")
SCOPE = os.path.join(TMP, "tureen-desktop")
OUTSIDE = os.path.join(TMP, "tureen-outside")

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32.FindWindowW.restype = wt.HWND
user32.FindWindowW.argtypes = [wt.LPCWSTR, wt.LPCWSTR]
user32.GetForegroundWindow.restype = wt.HWND
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.SetForegroundWindow.argtypes = [wt.HWND]
user32.BringWindowToTop.argtypes = [wt.HWND]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.AttachThreadInput.argtypes = [wt.DWORD, wt.DWORD, wt.BOOL]

WM_APP = 0x8000
WM_TUREEN_TRAY = WM_APP + 2  # pal_win_modules.cpp
TRAY_ICON, NOTE_ICON = 1, 2
WM_CONTEXTMENU = 0x007B
NIN_SELECT = 0x0400
NIN_BALLOONUSERCLICK = 0x0405


# ---- input -----------------------------------------------------------------

class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wt.WORD), ("wScan", wt.WORD), ("dwFlags", wt.DWORD), ("time", wt.DWORD),
                ("dwExtraInfo", ctypes.c_size_t)]


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", wt.LONG), ("dy", wt.LONG), ("mouseData", wt.DWORD), ("dwFlags", wt.DWORD),
                ("time", wt.DWORD), ("dwExtraInfo", ctypes.c_size_t)]


class _INPUT(ctypes.Union):
    _fields_ = [("ki", KEYBDINPUT), ("mi", MOUSEINPUT)]


class INPUT(ctypes.Structure):
    _fields_ = [("type", wt.DWORD), ("u", _INPUT)]


KEYEVENTF_KEYUP, KEYEVENTF_UNICODE = 0x0002, 0x0004
VK = {"return": 0x0D, "enter": 0x0D, "escape": 0x1B, "tab": 0x09, "down": 0x28, "up": 0x26, "left": 0x25,
      "right": 0x27, "space": 0x20, "ctrl": 0x11, "shift": 0x10, "alt": 0x12}


def send(inputs):
    arr = (INPUT * len(inputs))(*inputs)
    if user32.SendInput(len(inputs), arr, ctypes.sizeof(INPUT)) != len(inputs):
        print(f"DRIVER SendInput failed ({ctypes.get_last_error()})", flush=True)


def key_input(vk, up=False, scan=0, flags=0):
    i = INPUT(type=1)
    i.u.ki = KEYBDINPUT(wVk=vk, wScan=scan, dwFlags=flags | (KEYEVENTF_KEYUP if up else 0))
    return i


def press(combo):
    """'ctrl+shift+k', 'Return', 'Down' ..."""
    parts = combo.lower().split("+")
    vks = []
    for p in parts:
        if p in VK:
            vks.append(VK[p])
        elif len(p) == 1:
            vks.append(ord(p.upper()))
        else:
            raise ValueError("unknown key " + p)
    send([key_input(v) for v in vks] + [key_input(v, up=True) for v in reversed(vks)])


def type_text(text):
    for ch in text:
        send([key_input(0, scan=ord(ch), flags=KEYEVENTF_UNICODE),
              key_input(0, up=True, scan=ord(ch), flags=KEYEVENTF_UNICODE)])
        time.sleep(0.005)


def focus(hwnd):
    """SetForegroundWindow from another process: borrow the foreground thread's input state."""
    fg = user32.GetForegroundWindow()
    me = kernel32.GetCurrentThreadId()
    other = user32.GetWindowThreadProcessId(fg, None) if fg else 0
    if other and other != me:
        user32.AttachThreadInput(me, other, True)
    user32.BringWindowToTop(hwnd)
    user32.SetForegroundWindow(hwnd)
    if other and other != me:
        user32.AttachThreadInput(me, other, False)


def find_window(title, cls=None, seconds=15):
    for _ in range(int(seconds * 10)):
        h = user32.FindWindowW(cls, title)
        if h and (cls == "TureenTray" or user32.IsWindowVisible(h)):
            return h
        time.sleep(0.1)
    return None


# ---- HTTP (the same answers as gui_session.py) -----------------------------

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def send(self, status, body=b"", ctype="text/plain", headers=()):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in headers:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/data.json":
            return self.send(200, b'{"hello":"tureen"}', "application/json")
        if self.path == "/moved":
            return self.send(302, headers=[("Location", "/data.json")])
        if self.path == "/away":
            return self.send(302, headers=[("Location", "http://127.0.0.1:47812/")])
        if self.path == "/big":
            return self.send(200, b"x" * (2 << 20))
        if self.path == "/slow":
            time.sleep(3)
            return self.send(200, b"late")
        return self.send(404)

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode()
        if self.path == "/echo":
            r = {"method": "POST", "body": body, "test": self.headers.get("X-Test")}
            return self.send(200, json.dumps(r).encode(), "application/json")
        return self.send(404)


# ---- driver ----------------------------------------------------------------

def post_tray(icon, event, x=200, y=200):
    h = find_window(None, "TureenTray", 5)
    if not h:
        print("DRIVER no TureenTray window", flush=True)
        return
    user32.PostMessageW(h, WM_TUREEN_TRAY, (y << 16) | x, (icon << 16) | event)


def drive(action):
    try:
        if "notification" in action:
            # The app ignores clicks once one arrived or the balloon went away.
            for _ in range(5):
                time.sleep(0.4)
                post_tray(NOTE_ICON, NIN_BALLOONUSERCLICK)
            return
        if "tray" in action:
            if action["tray"] == "activate":
                post_tray(TRAY_ICON, NIN_SELECT)
                return
            # The context menu: focus the app first, so that its menu may take the foreground.
            main = find_window("Tureen desktop")
            if main:
                focus(main)
            post_tray(TRAY_ICON, WM_CONTEXTMENU)
            time.sleep(1.0)
            steps = {"Show": ["Down"], "Bye": ["Down", "Down"]}.get(action.get("label"), [])
            for s in steps + ["Return"]:
                press(s)
                time.sleep(0.25)
            return
        if "launch" in action:
            print("DRIVER launch is not supported on Windows", flush=True)
            return
        title = action.get("title")
        if title:
            h = find_window(title)
            if not h:
                print(f"DRIVER no window {title!r}", flush=True)
                return
            time.sleep(0.7)  # let the dialog create its controls and take focus
            focus(h)
            time.sleep(0.3)
        for step in action.get("steps", []):
            if isinstance(step, str):
                press(step)
            elif "type" in step:
                type_text(step["type"])
            elif "sleep" in step:
                time.sleep(step["sleep"] / 1000)
            time.sleep(0.25)
        if title and action.get("closes", True):
            time.sleep(3)
            if find_window(title, seconds=0.1):
                print(f"DRIVER still open after the steps: {title!r}", flush=True)
    except Exception as e:  # report, never kill the session
        print(f"DRIVER error {e!r}", flush=True)


def main():
    app = sys.argv[1]
    for d in (TMP, SCOPE, OUTSIDE):
        os.makedirs(d, exist_ok=True)
    with open(os.path.join(OUTSIDE, "picked.txt"), "w") as f:
        f.write("picked by the user")
    env = dict(os.environ, TMP=TMP, TEMP=TMP, no_proxy="127.0.0.1,localhost", NO_PROXY="127.0.0.1,localhost")
    server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    p = subprocess.Popen([app, *sys.argv[2:]], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         encoding="utf-8", errors="replace")
    for line in p.stdout:
        sys.stdout.write(line)
        sys.stdout.flush()
        if line.startswith("LOG "):
            try:
                msg = json.loads(line[4:])
            except ValueError:
                continue
            if isinstance(msg, dict) and isinstance(msg.get("drive"), dict):
                threading.Thread(target=drive, args=(msg["drive"],), daemon=True).start()
    code = p.wait()
    server.shutdown()
    shutil.rmtree(ROOT, ignore_errors=True)
    sys.exit(code)


if __name__ == "__main__":
    main()
