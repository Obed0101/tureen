// Tureen page bridge (specs/core/IPC.md). Injected at document start in the
// top frame. Exposes window.__tureen: invoke, on, emit, stream.
(() => {
  "use strict";
  if (window.__tureen) return;
  const wk = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.tureen;
  const android = window.tureenAndroid;
  const cw = android || (window.chrome && window.chrome.webview);
  const BASE = "/__tureen/";

  class TureenError extends Error {
    constructor(code, message, details, op) {
      super(message || code);
      this.name = "TureenError";
      this.code = code;
      if (details !== undefined) this.details = details;
      if (op !== undefined) this.op = op;
    }
  }

  // ---- message channel: send a JSON string, get the reply JSON string ----
  let send;
  if (wk) {
    // WebKitGTK and WKWebView: postMessage resolves with the native reply.
    send = (text) => wk.postMessage(text);
  } else if (cw) {
    // WebView2 has no reply channel: correlate "<n>:<json>" both ways.
    const waiting = new Map();
    let next = 1;
    cw.addEventListener("message", (e) => {
      const s = typeof e.data === "string" ? e.data : "";
      if (android && s.startsWith("event:")) {
        recv(JSON.parse(s.slice(6)));
        return;
      }
      const colon = s.indexOf(":");
      const n = Number(s.slice(0, colon));
      const p = waiting.get(n);
      if (colon < 0 || !p) return;
      waiting.delete(n);
      p(s.slice(colon + 1));
    });
    if (android) android.postMessage("ready");
    send = (text) =>
      new Promise((resolve) => {
        const n = next++;
        waiting.set(n, resolve);
        cw.postMessage(n + ":" + text);
      });
  } else {
    send = () => Promise.reject(new TureenError("E_UNSUPPORTED", "no native bridge"));
  }

  const parse = (text) => (typeof text === "string" ? JSON.parse(text) : text);
  const settle = (env) => {
    if (env && env.k === "result" && env.ok === true) return env.value;
    const err = (env && env.error) || { code: "E_INTERNAL", message: "malformed reply" };
    throw new TureenError(err.code, err.message, err.details);
  };

  let nextId = 1;
  const toBytes = (body) => {
    if (body instanceof ArrayBuffer || ArrayBuffer.isView(body) || body instanceof Blob) return body;
    throw new TureenError("E_INVALID_ARGUMENT", "body must be an ArrayBuffer, a typed array or a Blob");
  };

  async function invoke(op, args, opts) {
    opts = opts || {};
    const id = nextId++;
    const env = { k: "call", id, op, args: args === undefined ? {} : args };
    if (opts.timeoutMs !== undefined) env.timeoutMs = opts.timeoutMs;
    const signal = opts.signal;
    if (signal && signal.aborted) throw new TureenError("E_CANCELLED", "aborted before start");
    let onAbort;
    const aborted = new Promise((_, reject) => {
      onAbort = () => {
        send(JSON.stringify({ k: "cancel", id })).catch(() => {});
        reject(new TureenError("E_CANCELLED", "aborted"));
      };
      if (signal) signal.addEventListener("abort", onAbort, { once: true });
    });
    const work = (async () => {
      if (opts.body === undefined && !opts.binary) return settle(parse(await send(JSON.stringify(env))));
      if (android) throw new TureenError("E_UNSUPPORTED", "no Android byte channel");
      // Byte channel: same-origin POST to the app scheme, no socket.
      const url = BASE + "call?env=" + encodeURIComponent(JSON.stringify(env));
      const res = await fetch(url, {
        method: "POST",
        body: opts.body === undefined ? new Uint8Array(0) : toBytes(opts.body),
        cache: "no-store",
      });
      if (res.headers.get("x-tureen-ok") === "1") return new Uint8Array(await res.arrayBuffer());
      if (!res.ok) throw new TureenError("E_INTERNAL", "byte channel status " + res.status);
      return settle(await res.json());
    })();
    try {
      return await Promise.race([work, aborted]);
    } catch (e) {
      if (e instanceof TureenError && e.op === undefined) e.op = op;
      throw e;
    } finally {
      if (signal) signal.removeEventListener("abort", onAbort);
    }
  }

  // ---- events ----
  const listeners = new Map();
  function on(name, fn) {
    if (typeof fn !== "function") throw new TypeError("listener must be a function");
    let set = listeners.get(name);
    if (!set) listeners.set(name, (set = new Set()));
    set.add(fn);
    return () => set.delete(fn);
  }
  async function emit(name, payload) {
    const msg = { k: "event", name };
    if (payload !== undefined) msg.payload = payload;
    await send(JSON.stringify(msg));
  }
  function recv(msg) {
    if (!msg || msg.k !== "event") return;
    const set = listeners.get(msg.name);
    if (!set) return;
    for (const fn of Array.from(set)) {
      try {
        fn(msg.payload);
      } catch (e) {
        setTimeout(() => {
          throw e;
        });
      }
    }
  }

  // ---- native -> page streams (pull model with credit, E3) ----
  function stream(id) {
    let seq = 0;
    let done = false;
    const sid = Number(id);
    if (!Number.isSafeInteger(sid) || sid < 1) throw new TureenError("E_INVALID_ARGUMENT", "bad stream id");
    if (android) throw new TureenError("E_UNSUPPORTED", "no Android byte channel");
    return new ReadableStream({
      async pull(controller) {
        // Requesting chunk `seq` acknowledges every chunk before it.
        const res = await fetch(BASE + "stream/" + sid + "/" + seq + "?ack=" + seq, { cache: "no-store" });
        if (!res.ok) {
          done = true;
          controller.error(new TureenError(res.status === 429 ? "E_LIMIT" : "E_INTERNAL", await res.text()));
          return;
        }
        const last = res.headers.get("x-tureen-last") === "1";
        controller.enqueue(new Uint8Array(await res.arrayBuffer()));
        seq++;
        if (last) {
          done = true;
          controller.close();
        }
      },
      cancel() {
        if (!done) fetch(BASE + "stream/" + sid + "/close?ack=" + seq, { cache: "no-store" }).catch(() => {});
      },
    }, { highWaterMark: 0 });
  }

  const api = Object.freeze({ invoke: typeof adaptInvoke === "function" ? adaptInvoke(invoke) : invoke,
                              on, emit, stream, TureenError });
  Object.defineProperty(window, "__tureen", { value: api, writable: false, configurable: false });
  Object.defineProperty(window, "__tureen_recv", { value: recv, writable: false, configurable: false });
})();
