// Tureen page bridge (specs/core/IPC.md). Injected at document start in the
// top frame. Exposes window.__tureen: invoke, on, emit, stream. Calls with
// input stream ports pass { streams: { port: source } } to invoke.
(() => {
  "use strict";
  if (window.__tureen) return;
  const wk = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.tureen;
  const android = window.tureenAndroid;
  const cw = android || (window.chrome && window.chrome.webview);
  const baseUrl = () => {
    const origin = globalThis.__TUREEN_DEV_ASSET_ORIGIN;
    const token = globalThis.__TUREEN_DEV_ASSET_TOKEN;
    if (typeof origin === "string" && origin && typeof token === "string" && token)
      return origin.replace(/\/+$/, "") + "/" + token + "/__tureen/";
    return "/__tureen/";
  };
  const devFetchHeaders = () => {
    const origin = globalThis.__TUREEN_DEV_ASSET_ORIGIN;
    const token = globalThis.__TUREEN_DEV_ASSET_TOKEN;
    if (typeof origin === "string" && origin && typeof token === "string" && token)
      return { "X-Tureen-Window-Token": String(globalThis.__TUREEN_WINDOW_TOKEN || "") };
    return {};
  };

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

  // ---- JS -> native input streams (M2) ----
  // The runtime pulls one chunk per native upload-pull message while the
  // sidecar has credit. Each chunk is a bounded same-origin POST to the app
  // scheme; the reader is only advanced when the runtime asks for data.
  const uploads = new Map();  // call id -> Map(port -> state)

  const asBytes = (chunk) => {
    if (chunk instanceof Uint8Array) return chunk;
    if (chunk instanceof ArrayBuffer) return new Uint8Array(chunk);
    if (ArrayBuffer.isView(chunk)) return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
    throw new TureenError("E_INVALID_ARGUMENT", "stream chunk must be bytes");
  };

  function makeUploadState(call, port, source) {
    const st = { call, port, seq: 0, pulling: false, aborted: false, done: false, pending: null, offset: 0 };
    if (source && typeof source.getReader === "function") {
      st.reader = source.getReader();
      st.next = async () => {
        const r = await st.reader.read();
        return r.done ? null : r.value;
      };
    } else if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {
      const all = asBytes(source).slice();
      let at = 0;
      st.next = async () => {
        if (at >= all.length) return null;
        const rest = all.subarray(at);
        at = all.length;
        return rest;
      };
    } else if (typeof Blob !== "undefined" && source instanceof Blob) {
      let all = null;
      st.next = async () => {
        if (!all) all = new Uint8Array(await source.arrayBuffer());
        if (!st.blobAt) st.blobAt = 0;
        if (st.blobAt >= all.length) return null;
        const rest = all.subarray(st.blobAt);
        st.blobAt = all.length;
        return rest;
      };
    } else {
      throw new TureenError("E_INVALID_ARGUMENT",
        "stream input must be a ReadableStream, ArrayBuffer, typed array or Blob");
    }
    return st;
  }

  function removeUpload(st) {
    const map = uploads.get(st.call);
    if (!map) return;
    map.delete(st.port);
    if (map.size === 0) uploads.delete(st.call);
  }

  function abortUploadState(st, code, reason) {
    if (st.aborted) return;
    st.aborted = true;
    st.done = true;
    removeUpload(st);
    if (st.reader) {
      const reader = st.reader;
      st.reader = null;
      const release = () => {
        try { reader.releaseLock(); } catch (_) { /* a pending read still holds the lock */ }
      };
      try {
        const why = code ? (reason !== undefined ? reason : new TureenError(code, "upload aborted")) : undefined;
        const p = reader.cancel(why);
        if (p && typeof p.then === "function") p.then(release, release);
        else release();
      } catch (_) {
        /* reader may already be closed */
        release();
      }
    }
  }

  function abortUploads(call, port, code) {
    const map = uploads.get(Number(call));
    if (!map) return;
    for (const [p, st] of Array.from(map)) {
      if (!port || p === port) abortUploadState(st, code);
    }
  }

  function reportUploadError(st, code, message) {
    const known = new Set(["E_PERMISSION_DENIED", "E_INVALID_ARGUMENT", "E_NOT_FOUND", "E_ALREADY_EXISTS",
      "E_UNSUPPORTED", "E_CANCELLED", "E_TIMEOUT", "E_LIMIT", "E_IO", "E_NETWORK", "E_BUSY", "E_SIGNATURE",
      "E_INTERNAL", "E_PLUGIN_CRASHED", "E_PROTOCOL"]);
    const c = known.has(code) ? code : "E_IO";
    send(JSON.stringify({ k: "upload-error", id: st.call, port: st.port, code: c,
                          message: String(message || "upload failed").slice(0, 4096) })).catch(() => {});
  }

  async function nextUploadPiece(st, max) {
    if (st.pending && st.offset < st.pending.length) {
      const end = Math.min(st.pending.length, st.offset + max);
      const piece = st.pending.slice(st.offset, end);
      st.offset = end;
      if (st.offset >= st.pending.length) { st.pending = null; st.offset = 0; }
      return { bytes: piece, last: false };
    }
    let empty = 0;
    for (;;) {
      const chunk = await st.next();
      if (chunk === null || chunk === undefined) return { bytes: new Uint8Array(0), last: true };
      const bytes = asBytes(chunk);
      if (bytes.length === 0) {
        // A zero-length frame is only valid with LAST. Empty source chunks are
        // skipped; yield periodically and fail clearly if a source never ends.
        if (++empty > 1024) throw new TureenError("E_LIMIT", "stream produced too many empty chunks");
        if ((empty & 31) === 0) await new Promise((resolve) => setTimeout(resolve, 0));
        continue;
      }
      if (bytes.length > max) {
        st.pending = bytes;
        st.offset = max;
        return { bytes: bytes.slice(0, max), last: false };
      }
      return { bytes: bytes.slice(), last: false };
    }
  }

  async function uploadPull(msg) {
    const call = Number(msg.call);
    const port = String(msg.port || "");
    const map = uploads.get(call);
    const st = map && map.get(port);
    if (!st || st.done || st.aborted) return;
    if (st.pulling) {
      // A fast sidecar can grant the next credit before the POST response
      // resolves in the page; keep that one pull and run it after this POST.
      st.queuedPull = msg;
      return;
    }
    st.pulling = true;
    try {
      const max = Math.max(4096, Math.min(Number(msg.chunkBytes) || 65536, 1048576));
      const piece = await nextUploadPiece(st, max);
      if (st.aborted) return;
      const query = "call=" + encodeURIComponent(String(call)) + "&port=" + encodeURIComponent(port) +
                    "&seq=" + st.seq + "&last=" + (piece.last ? "1" : "0");
      const res = await fetch(baseUrl() + "upload?" + query,
        { method: "POST", body: piece.bytes, cache: "no-store", headers: devFetchHeaders() });
      if (st.aborted) return;
      if (!res.ok) {
        const code = res.status === 410 ? "E_CANCELLED" : statusCode(res.status);
        // 410 means the runtime already closed this input stream; any other
        // status (including 409 sequence/pull mismatch) must reach the runtime.
        abortUploadState(st, code);
        if (res.status !== 410) reportUploadError(st, code, "upload failed with status " + res.status);
        return;
      }
      st.seq++;
      if (piece.last) {
        st.done = true;
        removeUpload(st);
      }
    } catch (e) {
      if (!st.aborted) {
        const code = e && e.code ? e.code : "E_IO";
        abortUploadState(st, code, e);
        reportUploadError(st, code, e && e.message ? e.message : String(e));
      }
    } finally {
      st.pulling = false;
      if (st.queuedPull && !st.done && !st.aborted) {
        const next = st.queuedPull;
        st.queuedPull = null;
        uploadPull(next).catch(() => {});
      } else {
        st.queuedPull = null;
      }
    }
  }

  async function invoke(op, args, opts) {
    opts = opts || {};
    const id = nextId++;
    const env = { k: "call", id, op, args: args === undefined ? {} : args };
    if (opts.timeoutMs !== undefined) env.timeoutMs = opts.timeoutMs;
    const streamSources = opts.streams && typeof opts.streams === "object" ? opts.streams : null;
    const streamPorts = streamSources ? Object.keys(streamSources) : [];
    if (streamPorts.length) {
      if (opts.body !== undefined) throw new TureenError("E_INVALID_ARGUMENT", "body cannot be combined with stream ports");
      if (android) throw new TureenError("E_UNSUPPORTED", "no Android byte channel");
      const map = new Map();
      try {
        for (const port of streamPorts) map.set(port, makeUploadState(id, port, streamSources[port]));
      } catch (e) {
        for (const st of map.values()) abortUploadState(st, "E_INVALID_ARGUMENT");
        e.op = op;
        throw e;
      }
      uploads.set(id, map);
      env.streams = streamPorts;
    }
    const signal = opts.signal;
    if (signal && signal.aborted) {
      abortUploads(id, null, "E_CANCELLED");
      throw new TureenError("E_CANCELLED", "aborted before start");
    }
    let onAbort;
    const aborted = new Promise((_, reject) => {
      onAbort = () => {
        send(JSON.stringify({ k: "cancel", id })).catch(() => {});
        abortUploads(id, null, "E_CANCELLED");
        reject(new TureenError("E_CANCELLED", "aborted"));
      };
      if (signal) signal.addEventListener("abort", onAbort, { once: true });
    });
    const work = (async () => {
      if (opts.body === undefined && !opts.binary) return settle(parse(await send(JSON.stringify(env))));
      if (android) throw new TureenError("E_UNSUPPORTED", "no Android byte channel");
      // Byte channel: same-origin POST to the app scheme, no socket.
      const url = baseUrl() + "call?env=" + encodeURIComponent(JSON.stringify(env));
      const res = await fetch(url, {
        method: "POST",
        body: opts.body === undefined ? new Uint8Array(0) : toBytes(opts.body),
        cache: "no-store",
        headers: devFetchHeaders(),
      });
      if (res.headers.get("x-tureen-ok") === "1") return new Uint8Array(await res.arrayBuffer());
      if (!res.ok) throw new TureenError("E_INTERNAL", "byte channel status " + res.status);
      return settle(await res.json());
    })();
    try {
      return await Promise.race([work, aborted]);
    } catch (e) {
      abortUploads(id, null, e && e.code ? e.code : "E_IO");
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
    if (!msg || typeof msg !== "object") return;
    if (msg.k === "upload-pull") {
      uploadPull(msg).catch(() => {});
      return;
    }
    if (msg.k === "upload-abort") {
      abortUploads(msg.call, msg.port, msg.code);
      return;
    }
    if (msg.k !== "event") return;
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

  const statusCode = (status) =>
    status === 408 ? "E_TIMEOUT" : status === 409 ? "E_BUSY" : status === 410 ? "E_CANCELLED" :
    status === 413 ? "E_LIMIT" : status === 429 ? "E_LIMIT" :
    status === 502 ? "E_PLUGIN_CRASHED" : status === 506 ? "E_PROTOCOL" :
    status === 404 ? "E_NOT_FOUND" : "E_INTERNAL";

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
        const res = await fetch(baseUrl() + "stream/" + sid + "/" + seq + "?ack=" + seq,
          { cache: "no-store", headers: devFetchHeaders() });
        if (!res.ok) {
          done = true;
          controller.error(new TureenError(statusCode(res.status), await res.text()));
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
        if (!done) fetch(baseUrl() + "stream/" + sid + "/close?ack=" + seq,
          { cache: "no-store", headers: devFetchHeaders() }).catch(() => {});
      },
    }, { highWaterMark: 0 });
  }

  const api = Object.freeze({ invoke: typeof adaptInvoke === "function" ? adaptInvoke(invoke) : invoke,
                              on, emit, stream, TureenError });
  Object.defineProperty(window, "__tureen", { value: api, writable: false, configurable: false });
  Object.defineProperty(window, "__tureen_recv", { value: recv, writable: false, configurable: false });

  // Tauri feature detection
  // (specs/core/API_DESIGN.md#drag-events-accent-openreveal-and-tauri-detection-p6b).
  // Tauri
  // apps and libraries test window.__TAURI_INTERNALS__; expose detection,
  // metadata and callback registration, but never window.__TAURI__. Tauri
  // commands are not routed: the shim's invoke handles app commands, and this
  // invoke rejects with a clear error so a bundled @tauri-apps/api cannot
  // assume arbitrary Tauri commands exist.
  if (!window.__TAURI_INTERNALS__) {
    const callbacks = new Map();
    let nextCallback = 1;
    const label = typeof globalThis.__tureen_label === "string" ? globalThis.__tureen_label : "";
    const internals = {
      metadata: { currentWindow: { label }, currentWebview: { label } },
      callbacks,
      transformCallback(callback, once) {
        const id = nextCallback++;
        callbacks.set(id, (payload) => {
          if (once) callbacks.delete(id);
          if (typeof callback === "function") return callback(payload);
        });
        return id;
      },
      unregisterCallback(id) {
        callbacks.delete(Number(id));
      },
      invoke() {
        return Promise.reject(new TureenError(
          "E_UNSUPPORTED",
          "window.__TAURI_INTERNALS__.invoke: Tureen does not execute Tauri commands; " +
            "use invoke from @tauri-apps/api (the Tureen shim) or @tureen/api"));
      },
    };
    Object.defineProperty(window, "__TAURI_INTERNALS__", { value: internals, writable: false, configurable: false });
  }

  // Tauri drag regions (P5b). WKWebView does not implement
  // -webkit-app-region, so a mousedown on [data-tauri-drag-region] starts the
  // native drag through the window.startDragging operation. Buttons and
  // interactive controls inside the region keep their own behavior, and
  // data-tauri-drag-region="false" disables the region. Like Tauri's drag.js,
  // the handler cancels the default mousedown action so a drag does not
  // select text.
  const INTERACTIVE =
    "button, a[href], input, textarea, select, option, label, summary, " +
    "[contenteditable]:not([contenteditable='false']), [role='button'], [role='link'], [role='menuitem']";
  // On macOS Tauri toggles maximize on the second mouseup, so a double-click
  // that turns into a drag cancels it. Keep the same state here.
  let dragDoubleClick = null;
  const dragRegionFor = (target) => {
    if (!(target instanceof Element)) return null;
    const region = target.closest("[data-tauri-drag-region]");
    if (!region || region.getAttribute("data-tauri-drag-region") === "false") return null;
    const interactive = target.closest(INTERACTIVE);
    if (interactive && region.contains(interactive)) return null;
    return region;
  };
  document.addEventListener("mousedown", (e) => {
    if (e.button !== 0 || e.defaultPrevented) return;
    dragDoubleClick = null;
    if (!dragRegionFor(e.target)) return;
    if (e.detail === 2) {
      dragDoubleClick = { x: e.clientX, y: e.clientY };
      return;
    }
    e.preventDefault();
    e.stopImmediatePropagation();
    api.invoke("window.startDragging").catch(() => {});
  });
  document.addEventListener("mouseup", (e) => {
    if (e.button !== 0 || e.detail !== 2 || !dragDoubleClick) return;
    const start = dragDoubleClick;
    dragDoubleClick = null;
    if (e.clientX !== start.x || e.clientY !== start.y) return;
    if (!dragRegionFor(e.target)) return;
    e.preventDefault();
    e.stopImmediatePropagation();
    api.invoke("window.toggleMaximize").catch(() => {});
  });
})();
