"use strict";
// Self-test of the Phase 6 modules against the real platform services
// (TUREEN_SELFTEST=1). runtime/ci/gui_session.py provides a private D-Bus
// session with a notification server and a tray host, a loopback HTTP
// server, a default browser that records URLs, and a driver that presses
// keys in dialogs and menus when the page asks for it through test.log.
// On Windows runtime/ci/win_session.py plays that role with fewer services:
// the checks it cannot drive are reported as skipped, never as passed.
const T = window.__tureen;
const WIN = navigator.userAgent.includes("Windows");
let SEP = "/";
class Skip extends Error {}
function skipOnWindows(why) {
  if (WIN) throw new Skip(why);
}
const out = document.getElementById("out");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let base = ""; // $TEMP/tureen-desktop, the fs scope
let outside = ""; // $TEMP/tureen-outside, reachable only through dialogs

function drive(action) {
  return T.invoke("test.log", { drive: action });
}
function waitFor(name, ms, pred = () => true) {
  return new Promise((resolve, reject) => {
    const off = T.on(name, (p) => {
      if (!pred(p)) return;
      off();
      clearTimeout(timer);
      resolve(p);
    });
    const timer = setTimeout(() => {
      off();
      reject(new Error("no " + name + " event within " + ms + " ms"));
    }, ms);
  });
}
async function fails(p, code) {
  try {
    await p;
  } catch (e) {
    if (code && e.code !== code) throw new Error("expected " + code + ", got " + e.code + ": " + e.message);
    return e;
  }
  throw new Error("expected " + (code || "an error") + ", got success");
}
async function poll(fn, ms) {
  const end = Date.now() + ms;
  let last;
  while (Date.now() < end) {
    try {
      const v = await fn();
      if (v) return v;
    } catch (e) {
      last = e;
    }
    await sleep(100);
  }
  throw new Error("timed out" + (last ? ": " + last.message : ""));
}
function eq(a, b, what) {
  if (JSON.stringify(a) !== JSON.stringify(b)) throw new Error(what + ": " + JSON.stringify(a) + " != " + JSON.stringify(b));
}
async function png() {
  const c = document.createElement("canvas");
  c.width = 16;
  c.height = 16;
  const g = c.getContext("2d");
  g.fillStyle = "#c0392b";
  g.fillRect(0, 0, 16, 16);
  const blob = await new Promise((r) => c.toBlob(r, "image/png"));
  return new Uint8Array(await blob.arrayBuffer());
}

const checks = {
  async setup() {
    const tmp = await T.invoke("path.tempDir");
    SEP = WIN && tmp.includes("\\") ? "\\" : "/";
    base = tmp + SEP + "tureen-desktop";
    outside = tmp + SEP + "tureen-outside";
    if (!(await T.invoke("fs.exists", { path: base }))) throw new Error("the session did not create " + base);
  },
  async fsFiles() {
    const p = base + "/notes/a.txt";
    await T.invoke("fs.mkdir", { path: base + "/notes", recursive: true });
    await T.invoke("fs.writeTextFile", { path: p, contents: "héllo" });
    eq(await T.invoke("fs.readTextFile", { path: p }), "héllo", "text");
    await T.invoke("fs.writeFile", { path: base + "/notes/b.bin" }, { body: new Uint8Array([0, 1, 2, 255]) });
    const bytes = await T.invoke("fs.readFile", { path: base + "/notes/b.bin" }, { binary: true });
    eq(Array.from(new Uint8Array(bytes)), [0, 1, 2, 255], "bytes");
    const names = (await T.invoke("fs.readDir", { path: base + "/notes" })).map((e) => e.name).sort();
    eq(names, ["a.txt", "b.bin"], "readDir");
    await fails(T.invoke("fs.readTextFile", { path: outside + SEP + "picked.txt" }), "E_PERMISSION_DENIED");
  },
  async fsWatch() {
    const w = await T.invoke("fs.watch", { path: base + "/notes" });
    const change = waitFor("fs.change", 5000, (p) => p.watch === w && p.changes.some((c) => c.path.endsWith("c.txt")));
    await T.invoke("fs.writeTextFile", { path: base + "/notes/c.txt", contents: "x" });
    await change;
    await T.invoke("fs.unwatch", { watch: w });
  },
  async dialogMessage() {
    await drive({ title: "Tureen message", steps: ["Return"] });
    await T.invoke("dialog.message", { title: "Tureen message", message: "Hello from the self-test" });
  },
  async dialogConfirm() {
    await drive({ title: "Tureen confirm", steps: ["Return"] });
    eq(await T.invoke("dialog.confirm", { title: "Tureen confirm", message: "Proceed?" }), true, "confirm (Yes)");
    await drive({ title: "Tureen confirm", steps: ["Escape"] });
    eq(await T.invoke("dialog.confirm", { title: "Tureen confirm", message: "Proceed?" }), false, "confirm (Esc)");
  },
  async dialogOpenGrantsRead() {
    const file = outside + SEP + "picked.txt";
    // The Windows file dialog starts with the focus in its file name box.
    await drive({ title: "Tureen open", steps: [...(WIN ? [] : ["ctrl+l"]), { type: file }, "Return"] });
    const picked = await T.invoke("dialog.open", { title: "Tureen open" });
    eq(picked, [file], "picked");
    eq(await T.invoke("fs.readTextFile", { path: file }), "picked by the user", "granted read");
    await fails(T.invoke("fs.writeTextFile", { path: file, contents: "x" }), "E_PERMISSION_DENIED");
    const grants = await T.invoke("dialog.listGrants");
    const g = grants.find((x) => x.path === file);
    if (!g || g.access !== "read") throw new Error(JSON.stringify(grants));
    await T.invoke("dialog.revokeGrant", { id: g.id });
    await fails(T.invoke("fs.readTextFile", { path: file }), "E_PERMISSION_DENIED");
  },
  async dialogSaveGrantsWrite() {
    const file = outside + SEP + "saved.txt";
    await drive({ title: "Tureen save", steps: ["ctrl+a", { type: file }, "Return"] });
    eq(await T.invoke("dialog.save", { title: "Tureen save", defaultName: "saved.txt" }), file, "saved");
    await T.invoke("fs.writeTextFile", { path: file, contents: "saved" });
    await fails(T.invoke("fs.writeTextFile", { path: outside + SEP + "other.txt", contents: "x" }), "E_PERMISSION_DENIED");
  },
  async dialogCancel() {
    await drive({ title: "Tureen open", steps: ["Escape"] });
    eq(await T.invoke("dialog.open", { title: "Tureen open" }), [], "cancelled");
  },
  async clipboard() {
    await T.invoke("clipboard.writeText", { text: "copied ✓" });
    eq(await T.invoke("clipboard.readText"), "copied ✓", "text");
    await T.invoke("clipboard.writeHtml", { html: "<b>bold</b>", text: "bold" });
    eq(await T.invoke("clipboard.readHtml"), "<b>bold</b>", "html");
    eq(await T.invoke("clipboard.readText"), "bold", "html alternative");
    const img = await png();
    await T.invoke("clipboard.writeImage", {}, { body: img });
    const back = new Uint8Array(await T.invoke("clipboard.readImage", {}, { binary: true }));
    if (back.length < 8 || back[1] !== 0x50 || back[2] !== 0x4e || back[3] !== 0x47) throw new Error("not a PNG");
  },
  async shellOpen() {
    await fails(T.invoke("shell.open", { url: "https://example.com/" }), "E_PERMISSION_DENIED");
    await fails(T.invoke("shell.open", { url: "file:///etc/passwd" }));
    skipOnWindows("rejections pass; no test browser records the opened URL on Windows");
    await T.invoke("shell.open", { url: "https://example.org/tureen?x=1" });
    const got = await poll(() => T.invoke("fs.readTextFile", { path: base + "/opened.txt" }), 10000);
    eq(got.trim(), "https://example.org/tureen?x=1", "browser got");
  },
  async notification() {
    if (WIN && (await T.invoke("notification.permissionState")) === "unavailable") {
      await fails(T.invoke("notification.show", { title: "x" }), "E_UNSUPPORTED");
      throw new Skip("no taskbar notification area in this session");
    }
    eq(await T.invoke("notification.permissionState"), "granted", "state");
    const clicked = waitFor("notification.click", 30000);
    const id = await T.invoke("notification.show", { title: "Build finished", body: "0 errors" });
    await drive({ notification: "click" });
    const p = await clicked;
    eq(p.id, id, "clicked id");
    // The driver clicks through the icon's callback message; it cannot read the balloon.
    if (WIN) return;
    const seen = JSON.parse(await poll(() => T.invoke("fs.readTextFile", { path: base + "/notifications.json" }), 5000));
    if (!seen.some((n) => n.summary === "Build finished" && n.body === "0 errors")) throw new Error(JSON.stringify(seen));
  },
  async windowMenu() {
    await T.invoke("menu.setWindowMenu", {
      items: [
        { label: "_File", items: [{ id: "kitchen", label: "Kitchen sink", accelerator: "Ctrl+Shift+K" }, { label: "-" }, { id: "quit", label: "Quit" }] },
        { label: "_View", items: [{ id: "dark", label: "Dark", checked: true }] },
      ],
    });
    const clicked = waitFor("menu.click", 10000);
    await drive({ title: "Tureen desktop", closes: false, steps: ["ctrl+shift+k"] });
    eq((await clicked).id, "kitchen", "accelerator");
    await T.invoke("menu.setWindowMenu", { items: [] });
  },
  async popupMenu() {
    if (WIN) {
      // The menu takes the keyboard only while the app has the foreground.
      await drive({ title: "Tureen desktop", closes: false, steps: [] });
      await sleep(1500);
    }
    await drive({ steps: [{ sleep: 800 }, "Down", "Return"] });
    eq(await T.invoke("menu.popup", { items: [{ id: "copy", label: "Copy" }, { id: "paste", label: "Paste" }] }), "copy", "picked");
    await drive({ steps: [{ sleep: 800 }, "Escape"] });
    eq(await T.invoke("menu.popup", { items: [{ id: "copy", label: "Copy" }] }), "", "dismissed");
  },
  async tray() {
    if (WIN) {
      try {
        await T.invoke("tray.set", { tooltip: "probe" });
      } catch (e) {
        if (e.code === "E_UNSUPPORTED") throw new Skip("no taskbar notification area in this session");
        throw e;
      }
    }
    await T.invoke("tray.set", { tooltip: "Tureen tray", items: [{ id: "show", label: "Show" }, { label: "-" }, { id: "bye", label: "Bye" }] }, { body: await png() });
    const click = waitFor("tray.click", 10000);
    await drive({ tray: "activate" });
    await click;
    const menu = waitFor("tray.menu", 10000);
    await drive({ tray: "menu", label: "Bye" });
    eq((await menu).id, "bye", "tray menu");
    if (WIN) return void (await T.invoke("tray.remove"));
    const host = JSON.parse(await poll(() => T.invoke("fs.readTextFile", { path: base + "/tray.json" }), 5000));
    if (host.title !== "Tureen tray" || host.width !== 16 || host.height !== 16 || host.labels.join() !== "Show,,Bye")
      throw new Error(JSON.stringify(host));
    await T.invoke("tray.remove");
  },
  async dragdropToggle() {
    await T.invoke("dragdrop.enable");
    await T.invoke("dragdrop.disable");
  },
  async storeAndLog() {
    await T.invoke("store.set", { key: "theme", value: { dark: true } });
    eq(await T.invoke("store.get", { key: "theme" }), { dark: true }, "store");
    await fails(T.invoke("store.get", { key: "x", store: "secrets" }), "E_PERMISSION_DENIED");
    await T.invoke("log.write", { level: "info", message: "self-test", fields: { n: 1 } });
  },
  async processRun() {
    if (WIN) {
      await fails(T.invoke("process.run", { command: "uname", args: ["-s"] }), "E_UNSUPPORTED");
      throw new Skip("process is not implemented on Windows");
    }
    const r = await T.invoke("process.run", { command: "uname", args: ["-s"] });
    eq(r.stdout.trim(), "Linux", "uname");
    await fails(T.invoke("process.run", { command: "uname", args: ["-a"] }), "E_INVALID_ARGUMENT");
    const exit = waitFor("process.exit", 5000);
    await T.invoke("process.spawn", { command: "uname", args: ["-m"] });
    eq((await exit).code, 0, "spawn exit");
  },
  async httpFetch() {
    const r = await T.invoke("http.fetch", { url: "http://127.0.0.1:47811/data.json" });
    eq([r.status, JSON.parse(r.body)], [200, { hello: "tureen" }], "data");
    if (r.headers["content-type"] !== "application/json") throw new Error(JSON.stringify(r.headers));
    const m = await T.invoke("http.fetch", { url: "http://127.0.0.1:47811/moved" });
    eq([m.status, m.url], [200, "http://127.0.0.1:47811/data.json"], "redirect");
    await fails(T.invoke("http.fetch", { url: "http://127.0.0.1:47811/away" }), "E_PERMISSION_DENIED");
    await fails(T.invoke("http.fetch", { url: "http://127.0.0.1:47811/big", maxBytes: 1000 }), "E_LIMIT");
    await fails(T.invoke("http.fetch", { url: "http://127.0.0.1:47811/slow", timeoutMs: 500 }), "E_TIMEOUT");
    const p = await T.invoke("http.fetch", { url: "http://127.0.0.1:47811/echo", method: "POST", body: "ping", headers: { "X-Test": "1" } });
    eq(JSON.parse(p.body), { method: "POST", body: "ping", test: "1" }, "echo");
  },
  async updaterRefusesUnsigned() {
    skipOnWindows("the Windows desktop build has no OpenSSL, so no updater; see test_modules in build-dist");
    await fails(T.invoke("updater.check"), "E_SIGNATURE");
    await fails(T.invoke("updater.install"), "E_SIGNATURE");
  },
  async deeplink() {
    eq(await T.invoke("deeplink.getCurrent"), ["tureen-desktop://open/42"], "argv links");
    skipOnWindows("argv links pass; single instance is not implemented on Windows");
    // A second launch with a link hands it to this instance and exits.
    const opened = waitFor("deeplink.open", 15000, (p) => p.url === "tureen-desktop://open/43");
    drive({ launch: ["tureen-desktop://open/43"] });
    await opened;
  },
};

async function selftest() {
  const results = [];
  let ok = true;
  for (const [name, fn] of Object.entries(checks)) {
    const t0 = performance.now();
    try {
      await fn();
      results.push({ name, ok: true, ms: Math.round(performance.now() - t0) });
    } catch (e) {
      if (e instanceof Skip) {
        results.push({ name, ok: true, skipped: e.message });
        continue;
      }
      ok = false;
      results.push({ name, ok: false, error: String((e && e.message) || e) });
    }
  }
  out.textContent = JSON.stringify(results, null, 2);
  await T.invoke("test.report", { app: "desktop", ok, results, userAgent: navigator.userAgent });
}
if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
else out.textContent = "Run with TUREEN_SELFTEST=1 under runtime/ci/gui_session.py.";
