#!/usr/bin/env python3
"""Desktop session for the Phase 6 GUI self-tests (Linux, under Xvfb).

Run inside `dbus-run-session` and an X server:

    gui_session.py <app-binary> [app args...]

It provides what a desktop normally does, so the real PAL code paths run:
  - org.freedesktop.Notifications: records notifications, can click them;
  - org.kde.StatusNotifierWatcher: a tray host that reads the item's
    properties and menu over D-Bus and can activate them;
  - a default browser (.desktop file) that records the URLs it is given;
  - an HTTP server on 127.0.0.1:47811 for http.fetch and the updater;
  - a driver that presses keys with xdotool when the page asks for it:
    the page calls test.log({drive: {...}}) and the app prints a LOG line.
    {"launch": [args]} starts a second instance of the app with `args`.
    A drive with a "title" waits for that window, presses the steps and
    reports if the window is still open 3 s later (unless "closes": false).

Files for the page go to $TMPDIR/tureen-desktop (its fs scope); files the
user "picks" in dialogs are in $TMPDIR/tureen-outside. Exit code: the app's.
"""
import http.server
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

import gi

gi.require_version("Gio", "2.0")
gi.require_version("GLib", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

PORT = 47811
ROOT = tempfile.mkdtemp(prefix="tureen-gui-")
TMP = os.path.join(ROOT, "tmp")
SCOPE = os.path.join(TMP, "tureen-desktop")
OUTSIDE = os.path.join(TMP, "tureen-outside")


def write_json(name, value):
    path = os.path.join(SCOPE, name)
    with open(path + ".part", "w") as f:
        json.dump(value, f)
    os.replace(path + ".part", path)


# ---- notifications ---------------------------------------------------------

NOTIFY_XML = """
<node><interface name='org.freedesktop.Notifications'>
<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>
<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>
<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>
<method name='CloseNotification'><arg type='u' direction='in'/></method>
<method name='GetCapabilities'><arg type='as' direction='out'/></method>
<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>
<arg type='s' direction='out'/><arg type='s' direction='out'/></method>
<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>
<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>
</interface></node>"""

WATCHER_XML = """
<node><interface name='org.kde.StatusNotifierWatcher'>
<method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>
<method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>
<property name='RegisteredStatusNotifierItems' type='as' access='read'/>
<property name='IsStatusNotifierHostRegistered' type='b' access='read'/>
<property name='ProtocolVersion' type='i' access='read'/>
<signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>
</interface></node>"""


class Desktop:
    def __init__(self):
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        self.notes = []
        self.items = []  # (bus name, object path)
        self.loop = GLib.MainLoop()

    def start(self):
        info = Gio.DBusNodeInfo.new_for_xml(NOTIFY_XML)
        self.bus.register_object("/org/freedesktop/Notifications", info.interfaces[0], self.on_notify, None, None)
        winfo = Gio.DBusNodeInfo.new_for_xml(WATCHER_XML)
        self.bus.register_object("/StatusNotifierWatcher", winfo.interfaces[0], self.on_watcher, self.watcher_prop,
                                 None)
        for name in ("org.freedesktop.Notifications", "org.kde.StatusNotifierWatcher"):
            r = self.bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                   "RequestName", GLib.Variant("(su)", (name, 4)), GLib.VariantType("(u)"),
                                   Gio.DBusCallFlags.NONE, 2000, None)
            assert r.unpack()[0] == 1, name
        threading.Thread(target=self.loop.run, daemon=True).start()

    def on_notify(self, conn, sender, path, iface, method, params, inv):
        if method == "Notify":
            app, replaces, icon, summary, body, actions, hints, timeout = params.unpack()
            nid = len(self.notes) + 1
            # Reply before publishing the note: a click emitted before the
            # reply would reach the app before it knows the server's id.
            inv.return_value(GLib.Variant("(u)", (nid,)))
            self.notes.append({"id": nid, "app": app, "summary": summary, "body": body, "actions": list(actions),
                               "sender": sender})
            write_json("notifications.json", self.notes)
        elif method == "GetCapabilities":
            inv.return_value(GLib.Variant("(as)", (["actions", "body"],)))
        elif method == "GetServerInformation":
            inv.return_value(GLib.Variant("(ssss)", ("tureen-test", "tureen", "1", "1.2")))
        else:
            inv.return_value(None)

    def click_notification(self):
        # The app may log the drive request before its Notify call arrives.
        # Sanitizer builds can take several seconds to send it.
        for _ in range(200):
            if self.notes:
                break
            time.sleep(0.1)
        if not self.notes:
            print("DRIVER no notification to click", flush=True)
            return
        n = self.notes[-1]
        self.bus.emit_signal(n["sender"], "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
                             "ActionInvoked", GLib.Variant("(us)", (n["id"], "default")))

    def on_watcher(self, conn, sender, path, iface, method, params, inv):
        if method == "RegisterStatusNotifierItem":
            service = params.unpack()[0]
            # A bus name registers /StatusNotifierItem; a path means the sender.
            item = (sender, service) if service.startswith("/") else (service, "/StatusNotifierItem")
            self.items.append(item)
            conn.emit_signal(None, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher",
                             "StatusNotifierItemRegistered", GLib.Variant("(s)", (item[0] + item[1],)))
        inv.return_value(None)

    def watcher_prop(self, conn, sender, path, iface, prop):
        if prop == "RegisteredStatusNotifierItems":
            return GLib.Variant("as", [a + b for a, b in self.items])
        if prop == "IsStatusNotifierHostRegistered":
            return GLib.Variant("b", True)
        return GLib.Variant("i", 0)

    def call(self, dest, path, iface, method, params, reply=None):
        r = self.bus.call_sync(dest, path, iface, method, params, GLib.VariantType(reply) if reply else None,
                               Gio.DBusCallFlags.NONE, 5000, None)
        return r.unpack() if r else None

    def tray(self, action, label=None):
        for _ in range(50):
            if self.items:
                break
            time.sleep(0.1)
        dest, path = self.items[-1]
        get = lambda p: self.call(dest, path, "org.freedesktop.DBus.Properties", "Get",  # noqa: E731
                                  GLib.Variant("(ss)", ("org.kde.StatusNotifierItem", p)), "(v)")[0]
        pixmaps = get("IconPixmap")
        menu_path = get("Menu")
        _, layout = self.call(dest, menu_path, "com.canonical.dbusmenu", "GetLayout",
                              GLib.Variant("(iias)", (0, -1, [])), "(u(ia{sv}av))")
        children = layout[2]
        labels = [c[1].get("label", "") for c in children]
        write_json("tray.json", {"title": get("Title"), "width": pixmaps[0][0] if pixmaps else 0,
                                 "height": pixmaps[0][1] if pixmaps else 0, "labels": labels,
                                 "status": get("Status")})
        if action == "activate":
            self.call(dest, path, "org.kde.StatusNotifierItem", "Activate", GLib.Variant("(ii)", (0, 0)))
        elif action == "menu":
            item = next(c for c in children if c[1].get("label") == label)
            self.call(dest, menu_path, "com.canonical.dbusmenu", "Event",
                      GLib.Variant("(isvu)", (item[0], "clicked", GLib.Variant("i", 0), 0)))


# ---- HTTP ------------------------------------------------------------------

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
        if self.path == "/update/app.json":
            target = "linux-arm64" if os.uname().machine == "aarch64" else "linux-x64"
            m = {"name": "dev.tureen.samples.desktop", "version": "9.0.0", "target": target,
                 "files": [{"path": "x.txt", "size": 1, "blake3": "0" * 64, "url": "x.txt"}]}
            return self.send(200, json.dumps(m).encode(), "application/json")
        if self.path == "/update/app.json.minisig":
            return self.send(200, b"untrusted comment: not a real signature\nRWQAAAAAAAAAAA==\n")
        return self.send(404)

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode()
        if self.path == "/echo":
            r = {"method": "POST", "body": body, "test": self.headers.get("X-Test")}
            return self.send(200, json.dumps(r).encode(), "application/json")
        return self.send(404)


# ---- driver ----------------------------------------------------------------

LAUNCH = {}  # the app's executable and environment, for "launch" actions

def xdotool(*args, check=False):
    return subprocess.run(["xdotool", *args], capture_output=True, text=True, check=check)


def drive(desk, action):
    try:
        if "launch" in action:
            # A second instance of the app; it should hand its links over and exit.
            r = subprocess.run([LAUNCH["exe"], *action["launch"]], env=LAUNCH["env"], capture_output=True, text=True,
                               timeout=30)
            print(f"DRIVER second instance exit {r.returncode}", flush=True)
            return
        if "notification" in action:
            desk.click_notification()
            return
        if "tray" in action:
            desk.tray(action["tray"], action.get("label"))
            return
        if action.get("title"):
            # Wait for the window, then focus it.
            wid = ""
            for _ in range(150):
                r = xdotool("search", "--onlyvisible", "--name", "^" + action["title"] + "$")
                ids = r.stdout.split()
                if ids:
                    wid = ids[-1]
                    break
                time.sleep(0.1)
            if not wid:
                print(f"DRIVER no window {action['title']!r}", flush=True)
                return
            time.sleep(0.5)  # let the dialog map its widgets and take focus
            xdotool("windowactivate", "--sync", wid)
            xdotool("windowfocus", "--sync", wid)
            time.sleep(0.2)
        for step in action.get("steps", []):
            if isinstance(step, str):
                xdotool("key", "--clearmodifiers", step)
            elif "type" in step:
                if os.environ.get("TUREEN_TEST_PASTE_PATHS") == "1" and action.get("title") in (
                        "Tureen open", "Tureen save", "Export to-do list"):
                    # Per-key input triggers an X11/Cairo lock inversion even in
                    # a standalone GTK chooser. Keep the real chooser and Enter.
                    subprocess.run(["xclip", "-selection", "clipboard"], input=step["type"],
                                   text=True, check=True, timeout=5)
                    xdotool("key", "--clearmodifiers", "ctrl+v", check=True)
                else:
                    xdotool("type", "--delay", "5", step["type"])
            elif "sleep" in step:
                time.sleep(step["sleep"] / 1000)
            time.sleep(0.25)
        if action.get("title") and action.get("closes", True):
            time.sleep(3)
            r = xdotool("search", "--onlyvisible", "--name", "^" + action["title"] + "$")
            if r.stdout.split():
                focus = xdotool("getwindowfocus", "getwindowname").stdout.strip()
                print(f"DRIVER still open after the steps: {action['title']!r} (focus: {focus!r})", flush=True)
    except Exception as e:  # report, never kill the session
        print(f"DRIVER error {e!r}", flush=True)


# ---- session ---------------------------------------------------------------

def main():
    app = sys.argv[1]
    for d in (TMP, SCOPE, OUTSIDE):
        os.makedirs(d, exist_ok=True)
    with open(os.path.join(OUTSIDE, "picked.txt"), "w") as f:
        f.write("picked by the user")
    home = os.path.join(ROOT, "home")
    data = os.path.join(ROOT, "data")
    config = os.path.join(ROOT, "config")
    for d in (home, os.path.join(data, "applications"), config):
        os.makedirs(d, exist_ok=True)
    # The "browser": records the URL in the page's scope.
    browser = os.path.join(ROOT, "browser.sh")
    with open(browser, "w") as f:
        f.write(f'#!/bin/sh\nprintf "%s\\n" "$1" > "{SCOPE}/opened.part" && mv "{SCOPE}/opened.part" "{SCOPE}/opened.txt"\n')
    os.chmod(browser, 0o755)
    with open(os.path.join(data, "applications", "tureen-test-browser.desktop"), "w") as f:
        f.write("[Desktop Entry]\nType=Application\nName=Test browser\n"
                f"Exec={browser} %u\nMimeType=x-scheme-handler/http;x-scheme-handler/https;\nNoDisplay=true\n")
    with open(os.path.join(config, "mimeapps.list"), "w") as f:
        f.write("[Default Applications]\nx-scheme-handler/http=tureen-test-browser.desktop\n"
                "x-scheme-handler/https=tureen-test-browser.desktop\n")
    env = dict(os.environ, HOME=home, TMPDIR=TMP, XDG_DATA_HOME=data, XDG_CONFIG_HOME=config,
               XDG_CACHE_HOME=os.path.join(ROOT, "cache"), XDG_CURRENT_DESKTOP="X-Generic",
               GTK_USE_PORTAL="0", GDK_BACKEND="x11", NO_AT_BRIDGE="1",
               no_proxy="127.0.0.1,localhost", NO_PROXY="127.0.0.1,localhost")
    subprocess.run(["update-desktop-database", os.path.join(data, "applications")], capture_output=True)

    desk = Desktop()
    desk.start()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()

    # A copy of the app in its own directory: the updater writes next to it.
    appdir = os.path.join(ROOT, "app")
    os.makedirs(appdir)
    exe = os.path.join(appdir, os.path.basename(app))
    shutil.copy2(app, exe)
    if os.path.exists(app + ".tpak"):  # a packaged app: the runtime loads the pack next to it
        shutil.copy2(app + ".tpak", exe + ".tpak")
    LAUNCH.update(exe=exe, env=env)
    cmd = [exe, *sys.argv[2:]]
    if env.get("TUREEN_CHECK_SOCKETS") == "1":
        # Monitor the app, not the fixture's D-Bus daemon and HTTP server.
        cmd = [sys.executable, os.path.join(os.path.dirname(__file__), "sockets.py"), "--existing-display", *cmd]
    p = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         errors="replace")
    for line in p.stdout:
        sys.stdout.write(line)
        sys.stdout.flush()
        if line.startswith("LOG "):
            try:
                msg = json.loads(line[4:])
            except ValueError:
                continue
            if isinstance(msg, dict) and isinstance(msg.get("drive"), dict):
                threading.Thread(target=drive, args=(desk, msg["drive"]), daemon=True).start()
    code = p.wait()
    server.shutdown()
    shutil.rmtree(ROOT, ignore_errors=True)
    sys.exit(code)


if __name__ == "__main__":
    main()
