"use strict";
// Self-test of the core modules and the policy engine (TUREEN_SELFTEST=1).
const T = window.__tureen;
const out = document.getElementById("out");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function denied(p, reason) {
  try {
    await p;
  } catch (e) {
    if (e.code !== "E_PERMISSION_DENIED") throw new Error("expected E_PERMISSION_DENIED, got " + e.code + ": " + e.message);
    if (!e.details || e.details.reason !== reason)
      throw new Error("expected reason " + reason + ", got " + JSON.stringify(e.details));
    if (!Array.isArray(e.details.trace) || e.details.trace.length < 2) throw new Error("no trace in dev mode");
    return e;
  }
  throw new Error("expected a denial (" + reason + "), got success");
}
async function invalid(p) {
  try {
    await p;
  } catch (e) {
    if (e.code === "E_INVALID_ARGUMENT") return e;
    throw new Error("expected E_INVALID_ARGUMENT, got " + e.code);
  }
  throw new Error("expected E_INVALID_ARGUMENT, got success");
}
function waitFor(name, ms) {
  return new Promise((resolve, reject) => {
    const off = T.on(name, (p) => {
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

const checks = {
  async noDevOps() {
    for (const op of ["dev.eval", "dev.call", "ui.snapshot"]) {
      try { await T.invoke(op, {}); }
      catch (e) { if (e.code === "E_UNSUPPORTED") continue; throw e; }
      throw new Error("release accepted " + op);
    }
  },
  async appInfo() {
    const i = await T.invoke("app.getInfo");
    if (i.id !== "dev.tureen.samples.modules" || i.version !== "0.3.0" || !i.runtimeVersion) throw new Error(JSON.stringify(i));
  },
  async osInfo() {
    const i = await T.invoke("os.info");
    if (!["linux", "windows", "macos"].includes(i.platform) || !i.version || !i.locale) throw new Error(JSON.stringify(i));
  },
  async osSupports() {
    if ((await T.invoke("os.supports", { op: "window.setSize" })) !== true) throw new Error("window.setSize");
    if ((await T.invoke("os.supports", { op: "nope.nothing" })) !== false) throw new Error("nope.nothing");
  },
  async paths() {
    const d = await T.invoke("path.appDataDir");
    if (typeof d !== "string" || !d.endsWith("dev.tureen.samples.modules")) throw new Error(d);
    for (const op of ["appConfigDir", "appCacheDir", "appLogDir", "homeDir", "tempDir", "resourceDir"]) {
      const p = await T.invoke("path." + op);
      if (typeof p !== "string" || p.length === 0) throw new Error(op + ": " + p);
    }
  },
  async windowSelf() {
    await T.invoke("window.setTitle", { title: "Changed by the self-test" });
    await T.invoke("window.setSize", { width: 640, height: 480 });
    await T.invoke("window.focus");
    const i = await T.invoke("window.getInfo");
    if (i.label !== "main" || i.title !== "Changed by the self-test" || i.visible !== true) throw new Error(JSON.stringify(i));
    if (i.width !== 640 || i.height !== 480) throw new Error("size " + i.width + "x" + i.height);
  },
  async notGranted() {
    await denied(T.invoke("app.exit", { code: 0 }), "no-capability");
  },
  async scopeDenyRule() {
    const e = await denied(T.invoke("window.create", { label: "editor-locked" }), "scope-denied");
    if (e.details.rule !== "editor-locked") throw new Error(JSON.stringify(e.details));
  },
  async scopeNoAllowRule() {
    await denied(T.invoke("window.create", { label: "other" }), "scope-not-allowed");
    await denied(T.invoke("event.emit", { name: "secret:x" }), "scope-not-allowed");
  },
  async invalidArguments() {
    const e = await invalid(T.invoke("window.setSize", { width: 10, height: 300 }));
    if (!/params\.width/.test(e.message)) throw new Error(e.message);
    await invalid(T.invoke("window.setTitle", { title: "x", colour: "red" }));
    await invalid(T.invoke("window.setTitle", {}));
  },
  async unknownWindow() {
    try {
      await T.invoke("window.getInfo", { label: "editor-missing" });
    } catch (e) {
      if (e.code === "E_NOT_FOUND") return;
      throw new Error(e.code);
    }
    throw new Error("expected E_NOT_FOUND");
  },
  async editorIsolated() {
    const report = waitFor("editor:report", 20000);
    await T.invoke("window.create", { label: "editor-1", url: "/editor.html", title: "Editor", width: 400, height: 300 });
    const r = await report;
    if (r.list.code !== "E_PERMISSION_DENIED" || r.list.reason !== "no-capability") throw new Error(JSON.stringify(r));
    if (r.foreignEvent.code !== "E_PERMISSION_DENIED" || r.foreignEvent.reason !== "scope-not-allowed")
      throw new Error(JSON.stringify(r));
    const labels = (await T.invoke("window.list")).map((w) => w.label).sort();
    if (labels.join() !== "editor-1,editor-hidden,main") throw new Error(labels.join());
    await T.invoke("window.close", { label: "editor-1" });
    for (let i = 0; i < 50 && (await T.invoke("window.list")).length > 2; i++) await sleep(20);
    if ((await T.invoke("window.list")).length !== 2) throw new Error("editor-1 still open");
  },
  async windowVisibility() {
    // Declared hidden in tureen.json: open, not visible.
    const label = "editor-hidden";
    const info = async () => T.invoke("window.getInfo", { label });
    if ((await info()).visible !== false) throw new Error("editor-hidden is visible at start");
    await T.invoke("window.show", { label });
    if ((await info()).visible !== true) throw new Error("show");
    await T.invoke("window.hide", { label });
    const after = await info();
    if (after.visible !== false || after.title !== "Hidden") throw new Error("hide: " + JSON.stringify(after));
    // Opened hidden with window.create: its page loads and runs while hidden.
    const report = waitFor("editor:report", 20000);
    await T.invoke("window.create", { label: "editor-2", url: "/editor.html", visible: false });
    await report;
    if ((await T.invoke("window.getInfo", { label: "editor-2" })).visible !== false) throw new Error("editor-2 visible");
    await T.invoke("window.show", { label: "editor-2" });
    await T.invoke("window.hide", { label: "editor-2" });
    await T.invoke("window.focus", { label: "editor-2" });
    if ((await T.invoke("window.getInfo", { label: "editor-2" })).visible !== true) throw new Error("focus did not show");
    await invalid(T.invoke("window.create", { label: "editor-3", visible: "no" }));
    await T.invoke("window.close", { label: "editor-2" });
    for (let i = 0; i < 50 && (await T.invoke("window.list")).length > 2; i++) await sleep(20);
    // Hiding the caller hides the main window; show it again for the report.
    await T.invoke("window.hide");
    if ((await T.invoke("window.getInfo")).visible !== false) throw new Error("main not hidden");
    await T.invoke("window.show");
  },
  async appEvent() {
    const got = waitFor("app:hello", 5000);
    await T.invoke("event.emit", { name: "app:hello", payload: { n: 1 }, target: "main" });
    const p = await got;
    if (!p || p.n !== 1) throw new Error(JSON.stringify(p));
  },
  async manifestCsp() {
    const res = await fetch("/index.html", { cache: "no-store" });
    const csp = res.headers.get("content-security-policy") || "";
    // The manifest drops 'unsafe-inline' and blob: from the default CSP.
    if (!csp.includes("img-src 'self' data:") || csp.includes("unsafe-inline") || csp.includes("blob:"))
      throw new Error(csp);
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
      ok = false;
      results.push({ name, ok: false, error: String((e && e.message) || e) });
    }
  }
  out.textContent = JSON.stringify(results, null, 2);
  await T.invoke("test.report", { app: "modules", ok, results, userAgent: navigator.userAgent });
}
if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
else
  T.invoke("app.getInfo").then((i) => {
    out.textContent = JSON.stringify(i, null, 2);
  });
