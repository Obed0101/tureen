// Tureen dev bridge (dev runtimes only). Appended to the page bridge by
// tureen-dev-runtime; never part of release runtimes. Implements the page
// side of ui.snapshot, ui.act, dev.eval, logs and live reload level 1
// (specs/agents/AGENT_PROTOCOL.md, specs/devloop/LIVE_RELOAD.md).
//
// Page -> native: __tureen.emit("tureen-dev", msg) with msg.k one of
//   "log"    {level, text, source}
//   "ready"  {url, title}
//   "vite"   {kind: "update" | "error", paths, text}
//   "result" {id, ok, value | error}
// Native -> page: window.__tureen_dev.run(id, op, args).
(() => {
  "use strict";
  if (window.__tureen_dev || !window.__tureen || window.top !== window) return;
  const T = window.__tureen;

  // ---- outbound messages, with a rate limit for console floods ----
  let budget = 200;
  let dropped = 0;
  setInterval(() => {
    if (dropped) {
      const n = dropped;
      dropped = 0;
      raw({ k: "log", level: "warn", text: "tureen dev: " + n + " console messages dropped", source: "" });
    }
    budget = 200;
  }, 1000);
  const raw = (m) => {
    try {
      T.emit("tureen-dev", m).catch(() => {});
    } catch (_) {
      /* bridge unavailable: nothing to report to */
    }
  };
  const post = (m) => {
    if (m.k === "log" && budget-- <= 0) {
      dropped++;
      return;
    }
    if (m.k === "log" && m.text) {
      // A console call may have been handed a password value rather than
      // the input element. Do not forward such a message to any transport.
      const privateNodes = document.querySelectorAll('[data-tureen-redact],input[type="password" i]');
      if (privateNodes.length > 64) m.text = "[redacted]";
      else for (const el of privateNodes) {
        if ([el.value, el.textContent].some(v => typeof v === "string" && v && m.text.includes(v))) {
          m.text = "[redacted]";
          break;
        }
      }
    }
    if (m.k === "log" && window.__tureen_evidence)
      m.text = window.__tureen_evidence.redactMessage(m.text);
    raw(m);
  };

  // ---- console and errors ----
  const show = (a) => {
    if (typeof a === "string") return a;
    if (a instanceof Error) return a.stack ? a.message + "\n" + a.stack : String(a);
    try {
      const s = JSON.stringify(a);
      return s === undefined ? String(a) : s;
    } catch (_) {
      return String(a);
    }
  };
  // WebKit stack lines look like "fn@url:line:col"; frame 2 is the caller
  // of the console method.
  const caller = () => {
    const lines = (new Error().stack || "").split("\n");
    const l = lines[2] || "";
    const at = l.lastIndexOf("@");
    return at >= 0 ? l.slice(at + 1) : l;
  };
  for (const level of ["log", "info", "warn", "error", "debug"]) {
    const orig = console[level].bind(console);
    console[level] = (...args) => {
      orig(...args);
      const text = args.map(show).join(" ").slice(0, 8192);
      if (level === "debug" && text.startsWith("[vite] ")) vite(text);
      post({ k: "log", level, text, source: caller() });
    };
  }
  window.addEventListener("error", (e) => {
    const src = e.filename ? e.filename + ":" + e.lineno + ":" + e.colno : "";
    post({ k: "log", level: "error", text: "Uncaught " + (e.error ? show(e.error) : e.message), source: src });
  });
  window.addEventListener("unhandledrejection", (e) => {
    post({ k: "log", level: "error", text: "Unhandled rejection: " + show(e.reason), source: "" });
  });

  // ---- Vite HMR results, read from the messages of Vite's client ----
  function vite(text) {
    const upd = /^\[vite\] (?:hot updated|css hot updated): (.+)$/.exec(text);
    if (upd) post({ k: "vite", kind: "update", paths: [upd[1].trim()], at: Date.now() });
    else if (/^\[vite\] (?:failed|error)/i.test(text)) post({ k: "vite", kind: "error", text });
  }

  // ---- accessibility snapshot with refs ----
  const SKIP = new Set(["SCRIPT", "STYLE", "TEMPLATE", "NOSCRIPT", "HEAD", "META", "LINK"]);
  const INTERACTIVE = new Set([
    "button", "link", "textbox", "searchbox", "checkbox", "radio", "combobox", "listbox", "option",
    "slider", "spinbutton", "switch", "tab", "menuitem", "menuitemcheckbox", "menuitemradio", "treeitem",
  ]);
  const FROM_CONTENT = new Set([
    "button", "link", "heading", "cell", "columnheader", "rowheader", "listitem", "option", "tab",
    "menuitem", "treeitem", "paragraph", "alert", "status", "label", "switch", "checkbox", "radio",
  ]);
  const BY_TAG = {
    BUTTON: "button", H1: "heading", H2: "heading", H3: "heading", H4: "heading", H5: "heading", H6: "heading",
    SELECT: "combobox", TEXTAREA: "textbox", IMG: "img", NAV: "navigation", MAIN: "main", HEADER: "banner",
    FOOTER: "contentinfo", ASIDE: "complementary", FORM: "form", UL: "list", OL: "list", LI: "listitem",
    TABLE: "table", TR: "row", TD: "cell", TH: "columnheader", DIALOG: "dialog", P: "paragraph",
    PROGRESS: "progressbar", LABEL: "label", OUTPUT: "status",
  };
  const INPUT = {
    checkbox: "checkbox", radio: "radio", button: "button", submit: "button", reset: "button", image: "button",
    range: "slider", number: "spinbutton", search: "searchbox", hidden: null,
  };
  const clip = (s, n) => {
    s = String(s || "").replace(/\s+/g, " ").trim();
    return s.length > n ? s.slice(0, n - 1) + "…" : s;
  };
  const quote = (s) => JSON.stringify(s);

  function roleOf(el) {
    const r = el.getAttribute("role");
    if (r) return r.split(/\s+/)[0];
    if (el.tagName === "A") return el.hasAttribute("href") ? "link" : null;
    if (el.tagName === "INPUT") {
      const t = (el.getAttribute("type") || "text").toLowerCase();
      return t in INPUT ? INPUT[t] : "textbox";
    }
    if (el.isContentEditable && el.getAttribute("contenteditable") !== null) return "textbox";
    return BY_TAG[el.tagName] || null;
  }

  function nameOf(el, role) {
    const al = el.getAttribute("aria-label");
    if (al) return clip(al, 100);
    const lb = el.getAttribute("aria-labelledby");
    if (lb) {
      return clip(lb.split(/\s+/).map((id) => (document.getElementById(id) || {}).textContent || "").join(" "), 100);
    }
    if (el.labels && el.labels.length) return clip(Array.from(el.labels).map((l) => l.textContent).join(" "), 100);
    if (el.tagName === "IMG") return clip(el.getAttribute("alt"), 100);
    if (el.tagName === "INPUT" && /^(button|submit|reset)$/i.test(el.type)) return clip(el.value, 100);
    if (FROM_CONTENT.has(role)) return clip(el.innerText !== undefined ? el.innerText : el.textContent, 100);
    return clip(el.getAttribute("placeholder") || el.getAttribute("title"), 100);
  }

  function hidden(el) {
    if (el.hidden || el.getAttribute("aria-hidden") === "true") return true;
    const cs = getComputedStyle(el);
    return cs.display === "none" || cs.visibility === "hidden";
  }

  function attrsOf(el, role) {
    const a = [];
    if (role === "heading") a.push("level=" + (/^H(\d)$/.exec(el.tagName) || [0, el.getAttribute("aria-level") || 2])[1]);
    if ((role === "checkbox" || role === "radio" || role === "switch") && (el.checked || el.getAttribute("aria-checked") === "true"))
      a.push("checked");
    if (el.disabled || el.getAttribute("aria-disabled") === "true") a.push("disabled");
    if (document.activeElement === el && el !== document.body) a.push("focused");
    return a;
  }

  function valueOf(el, role) {
    if (el.matches("input[type=password],[data-tureen-mask]")) return "[redacted]";
    if (role === "textbox" || role === "searchbox" || role === "spinbutton" || role === "slider" || role === "combobox") {
      const v = "value" in el ? el.value : el.textContent;
      return clip(v, 200);
    }
    return null;
  }

  // Walks the DOM and returns nodes {el, role, name, depth, path, text}.
  function collect(root, dom = false, includeRoot = false) {
    const out = [];
    const walk = (node, depth, path) => {
      for (const c of node.childNodes) {
        if (c.nodeType === Node.TEXT_NODE) {
          const t = clip(c.textContent, 200);
          if (t) out.push({ text: t, depth });
          continue;
        }
        if (c.nodeType !== Node.ELEMENT_NODE || SKIP.has(c.tagName) || hidden(c)) continue;
        const role = roleOf(c) || (dom ? "generic" : null);
        if (!dom && (!role || role === "presentation" || role === "none" || role === "generic")) {
          walk(c, depth, path);
          continue;
        }
        const name = nameOf(c, role);
        const p = path + "/" + role;
        out.push({ el: c, role, name, depth, path: p, dom });
        if (dom || !FROM_CONTENT.has(role) || role === "listitem" || role === "cell") walk(c, depth + 1, p);
      }
    };
    walk(includeRoot ? {childNodes: [root]} : root, 0, "");
    return out;
  }

  let gen = 0;
  let refs = new Map(); // ref -> {el, role, name, path}
  let previous = new Map(); // the generation before, for re-identification

  function snapshot(args) {
    args = args || {};
    let root = document.body || document.documentElement;
    if (args.scope) {
      if (/^e\d+$/.test(args.scope)) root = resolve(args.scope, args.gen).el;
      else {
        try { root = document.querySelector(args.scope); }
        catch { throw new DevError("E_INVALID_ARGUMENT", "invalid scope selector"); }
        if (!root) throw new DevError("E_NOT_FOUND", "scope does not match an element");
      }
    }
    const mode = args.mode || "ax";
    if (!["ax", "dom", "ax+dom"].includes(mode)) throw new DevError("E_INVALID_ARGUMENT", "invalid snapshot mode");
    const nodes = collect(root, mode !== "ax", Boolean(args.scope));
    previous = refs;
    refs = new Map();
    gen++;
    let n = 0;
    const lines = [];
    const maxDepth = Number.isInteger(args.depth) ? args.depth : Infinity;
    const find = args.find ? String(args.find).toLowerCase() : null;
    for (const x of nodes) {
      if (x.depth > maxDepth) continue;
      const pad = "  ".repeat(x.depth) + "- ";
      let line;
      if (x.text !== undefined) {
        line = pad + "text " + quote(x.text);
      } else {
        const tag = "<" + x.el.localName + ">";
        line = pad + (mode === "dom" ? tag : x.role) + (x.name ? " " + quote(x.name) : "");
        if (mode === "ax+dom") line += " " + tag;
        const a = attrsOf(x.el, x.role);
        if (a.length) line += " [" + a.join("] [") + "]";
        if (args.boxes) {
          const b = x.el.getBoundingClientRect();
          line += " [box=" + [b.x,b.y,b.width,b.height].map(Math.round).join(",") + "]";
        }
        if (INTERACTIVE.has(x.role) || x.el.hasAttribute("onclick") || x.el.tabIndex >= 0) {
          const ref = "e" + ++n;
          refs.set(ref, x);
          line += " [ref=" + ref + "]";
        }
        const v = valueOf(x.el, x.role);
        if (v !== null) line += " value=" + quote(v);
      }
      if (find && !line.toLowerCase().includes(find)) continue;
      lines.push(line);
    }
    let tree = lines.join("\n");
    const truncated = tree.length > 400000;
    if (truncated) tree = tree.slice(0, 400000);
    return { gen, url: location.href, title: document.title, tree, refs: refs.size, truncated };
  }

  class DevError extends Error {
    constructor(code, message, extra) {
      super(message);
      this.code = code;
      this.extra = extra;
    }
  }

  // Returns {el, reidentified}. Refs of an older generation are re-identified
  // only when exactly one current element has the same role, name and path.
  function resolve(ref, g) {
    if (typeof ref !== "string" || !/^e\d+$/.test(ref)) throw new DevError("E_INVALID_ARGUMENT", "ref must look like e5");
    const stale = g !== undefined && g !== gen;
    const want = (stale ? (g === gen - 1 ? previous : new Map()) : refs).get(ref);
    if (!stale && want && want.el.isConnected) return { el: want.el, reidentified: false };
    if (!want) {
      if (stale) throw new DevError("E_STALE_REF", "ref " + ref + " is from generation " + g, { gen });
      throw new DevError("E_NOT_FOUND", "no element with ref " + ref + " in generation " + gen, { gen });
    }
    const matches = collect(document.body, want.dom).filter((x) => x.el && x.role === want.role && x.name === want.name && x.path === want.path);
    if (matches.length === 1) return { el: matches[0].el, reidentified: true };
    throw new DevError("E_STALE_REF", "ref " + ref + " no longer identifies one element; take a new snapshot", { gen });
  }

  const settle = () => new Promise((r) => requestAnimationFrame(() => setTimeout(r, 0)));
  const mouse = (el, type) => {
    const b = el.getBoundingClientRect();
    const init = { bubbles: true, cancelable: true, composed: true, clientX: b.left + b.width / 2, clientY: b.top + b.height / 2, button: 0 };
    const E = type.startsWith("pointer") && window.PointerEvent ? PointerEvent : MouseEvent;
    el.dispatchEvent(new E(type, init));
  };
  const setValue = (el, value) => {
    const proto = el instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype
      : el instanceof HTMLSelectElement ? HTMLSelectElement.prototype : HTMLInputElement.prototype;
    const d = Object.getOwnPropertyDescriptor(proto, "value");
    if (d && d.set && el instanceof proto.constructor) d.set.call(el, value);
    else if (el.isContentEditable) el.textContent = value;
    else throw new DevError("E_INVALID_ARGUMENT", "element does not take text");
  };

  async function act(args) {
    args = args || {};
    const action = args.action;
    let target = null;
    let reidentified = false;
    if (args.ref !== undefined) {
      const r = resolve(args.ref, args.gen);
      target = r.el;
      reidentified = r.reidentified;
    } else if (action !== "press" && action !== "scroll") {
      throw new DevError("E_INVALID_ARGUMENT", action + " needs a ref");
    }
    if (target && target.scrollIntoView) target.scrollIntoView({ block: "center", inline: "nearest" });
    switch (action) {
      case "drag": {
        const dest = resolve(args.to, args.gen).el;
        const dataTransfer = new DataTransfer();
        for (const [el, type] of [[target, "dragstart"], [dest, "dragenter"], [dest, "dragover"],
                                  [dest, "drop"], [target, "dragend"]])
          el.dispatchEvent(new DragEvent(type, { bubbles: true, cancelable: true, dataTransfer }));
        break;
      }
      case "click":
        if (target.disabled) throw new DevError("E_INVALID_ARGUMENT", "element is disabled");
        for (const t of ["pointerdown", "mousedown"]) mouse(target, t);
        if (target.focus) target.focus();
        for (const t of ["pointerup", "mouseup"]) mouse(target, t);
        target.click();
        break;
      case "hover":
        for (const t of ["pointerover", "pointerenter", "mouseover", "mouseenter", "pointermove", "mousemove"]) mouse(target, t);
        break;
      case "focus":
        target.focus();
        break;
      case "type": {
        if (typeof args.text !== "string") throw new DevError("E_INVALID_ARGUMENT", "type needs text");
        target.focus();
        setValue(target, args.text);
        target.dispatchEvent(new InputEvent("input", { bubbles: true, data: args.text, inputType: "insertText" }));
        target.dispatchEvent(new Event("change", { bubbles: true }));
        break;
      }
      case "select": {
        if (typeof args.value !== "string") throw new DevError("E_INVALID_ARGUMENT", "select needs value");
        setValue(target, args.value);
        target.dispatchEvent(new Event("input", { bubbles: true }));
        target.dispatchEvent(new Event("change", { bubbles: true }));
        break;
      }
      case "press": {
        if (typeof args.key !== "string" || !args.key) throw new DevError("E_INVALID_ARGUMENT", "press needs key");
        const el = target || document.activeElement || document.body;
        const init = { key: args.key, bubbles: true, cancelable: true, composed: true };
        const go = el.dispatchEvent(new KeyboardEvent("keydown", init));
        if (go && args.key === "Enter" && el.form && el.tagName === "INPUT") el.form.requestSubmit();
        el.dispatchEvent(new KeyboardEvent("keyup", init));
        break;
      }
      case "scroll": {
        const dx = Number(args.dx) || 0;
        const dy = args.dy === undefined ? 300 : Number(args.dy) || 0;
        (target || window).scrollBy(dx, dy);
        break;
      }
      default:
        throw new DevError("E_INVALID_ARGUMENT", "unknown action " + String(action));
    }
    await settle();
    return { ok: true, gen, reidentified };
  }

  // ---- live reload level 1 without a dev server: swap changed stylesheets ----
  function css(args) {
    const paths = new Set((args && args.paths) || []);
    const links = Array.from(document.querySelectorAll('link[rel="stylesheet"]')).filter((l) => {
      try {
        return paths.has(new URL(l.href, location.href).pathname);
      } catch (_) {
        return false;
      }
    });
    if (!links.length) return Promise.resolve({ applied: 0 });
    return Promise.all(
      links.map(
        (l) =>
          new Promise((resolve) => {
            const u = new URL(l.href, location.href);
            u.searchParams.set("tureen-t", String(Date.now()));
            const n = l.cloneNode();
            n.href = u.pathname + u.search;
            const done = () => {
              l.remove();
              resolve();
            };
            n.addEventListener("load", done, { once: true });
            n.addEventListener("error", done, { once: true });
            l.after(n);
          }),
      ),
    ).then(() => ({ applied: links.length, at: Date.now() }));
  }

  // Inspector refs are document-local. Looking at a panel must not invalidate
  // an automation client's in-flight snapshot or allocate strong DOM refs.
  const inspectRefs = new WeakMap();
  let nextInspectRef = 1;
  const privateSelector = '[data-tureen-redact],input[type="password" i]';
  const safeName = (el, role) => {
    const sources = [el, ...Array.from(el.labels || []),
      ...(el.getAttribute("aria-labelledby") || "").split(/\s+/).filter(Boolean).map(id => document.getElementById(id))];
    if (sources.some(n => n && (n.closest(privateSelector) || n.querySelector(privateSelector)))) return "[redacted]";
    const name = nameOf(el, role);
    return /authorization|cookie|bearer |ghp_|github_pat_|sk-|xoxb-|eyJh/i.test(name) ? "[redacted]" : name;
  };
  function elements() {
    const rows = [];
    function visit(el, depth) {
      if (rows.length >= 512 || depth >= 64 || SKIP.has(el.tagName)) return;
      const role = roleOf(el) || "generic";
      if (!inspectRefs.has(el)) inspectRefs.set(el, "d" + nextInspectRef++);
      const b = el.getBoundingClientRect();
      const row = { depth, ref: inspectRefs.get(el), tag: el.localName, role,
        name: safeName(el, role), hidden: hidden(el), box: [b.x, b.y, b.width, b.height].map(Math.round) };
      rows.push(row);
      if (!el.matches(privateSelector)) for (let c = el.firstElementChild; c && rows.length < 512; c = c.nextElementSibling)
        visit(c, depth + 1);
    }
    visit(document.body || document.documentElement, 0);
    return { nodes: rows, truncated: rows.length === 512 || rows.some(r => r.depth === 63) };
  }
  async function storage() {
    let localKeys = null, databases = null, storeKeys = null, storeError = null;
    try { localKeys = localStorage.length; } catch (_) {}
    try { databases = (await indexedDB.databases()).length; } catch (_) {}
    try { storeKeys = (await T.invoke("store.keys", {})).length; }
    catch (e) { storeError = e.code || "E_UNSUPPORTED"; }
    return { localKeys, databases, storeKeys, storeError };
  }
  async function timing() {
    const n = performance.getEntriesByType("navigation")[0];
    let frameIntervalMs = null;
    if (!document.hidden) frameIntervalMs = await Promise.race([
      new Promise(resolve => requestAnimationFrame(a => requestAnimationFrame(b => resolve(b - a)))),
      new Promise(resolve => setTimeout(() => resolve(null), 300))
    ]);
    return { documentAgeMs: Math.round(performance.now()), domReadyMs: n ? n.domContentLoadedEventEnd : null,
      loadMs: n ? n.loadEventEnd : null, heapBytes: performance.memory?.usedJSHeapSize ?? null, frameIntervalMs };
  }
  async function waitFor(args) {
    const timeout = args.timeoutMs ?? 5000;
    if (!Number.isInteger(timeout) || timeout < 0 || timeout > 10000)
      throw new DevError("E_INVALID_ARGUMENT", "timeoutMs must be 0..10000");
    const end = performance.now() + timeout;
    do {
      const result = snapshot(args);
      if (result.tree) return result;
      if (performance.now() >= end) break;
      await new Promise(resolve => setTimeout(resolve, 50));
    } while (true);
    throw new DevError("E_TIMEOUT", "no matching accessibility node");
  }
  const ops = { snapshot, act, css, elements, storage, performance: timing, waitFor, ping: () => ({ gen, url: location.href }) };

  function encodeError(e) {
    if (e instanceof DevError) return Object.assign({ code: e.code, message: e.message }, e.extra || {});
    return { code: "E_INTERNAL", message: show(e) };
  }

  const api = Object.freeze({
    // The test driver and inspector use the same accessible roles and names.
    roleOf, nameOf,
    run(id, op, args) {
      Promise.resolve()
        .then(() => {
          if (!Object.prototype.hasOwnProperty.call(ops, op)) throw new DevError("E_UNSUPPORTED", "unknown dev op " + op);
          return ops[op](args);
        })
        .then(
          (value) => raw({ k: "result", id, ok: true, value }),
          (e) => raw({ k: "result", id, ok: false, error: encodeError(e) }),
        );
    },
    // Used by dev.eval: the native side wraps the expression itself.
    settle(id, p) {
      Promise.resolve(p).then(
        (v) => {
          let value;
          try {
            value = v === undefined ? null : JSON.parse(JSON.stringify(v));
          } catch (_) {
            value = String(v);
          }
          raw({ k: "result", id, ok: true, value });
        },
        (e) => {
          // Errors from __tureen.invoke keep their code (E_PERMISSION_DENIED, ...).
          const coded = e && typeof e.code === "string" && /^E_[A-Z_]+$/.test(e.code);
          const error = { code: coded ? e.code : "E_EVAL", message: coded ? e.message : show(e) };
          if (coded && e.details !== undefined) error.details = e.details;
          raw({ k: "result", id, ok: false, error });
        },
      );
    },
  });
  Object.defineProperty(window, "__tureen_dev", { value: api, writable: false, configurable: false });

  const ready = () => raw({ k: "ready", url: location.href, title: document.title, at: Date.now() });
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", ready, { once: true });
  else ready();
})();
