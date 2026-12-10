"use strict";
const T = window.__tureen;
const out = document.getElementById("out");
document.getElementById("form").addEventListener("submit", async (e) => {
  e.preventDefault();
  try {
    const r = await T.invoke("hello.greet", { name: document.getElementById("name").value });
    out.textContent = r.message;
  } catch (err) {
    out.textContent = err.code + ": " + err.message;
  }
});

// ---- self-test (TUREEN_SELFTEST=1) ----
// tureen://app on WebKit, https://tureen.localhost on WebView2.
const home = location.origin;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function expectError(code, p) {
  try {
    await p;
  } catch (e) {
    if (e.code === code) return true;
    throw new Error("expected " + code + ", got " + (e.code || e));
  }
  throw new Error("expected " + code + ", got success");
}

const checks = {
  async greet() {
    const r = await T.invoke("hello.greet", { name: "Ada" });
    if (r.message !== "Hello, Ada!") throw new Error(JSON.stringify(r));
  },
  async invalidArgument() {
    await expectError("E_INVALID_ARGUMENT", T.invoke("hello.greet", { name: 5 }));
  },
  async unknownOp() {
    await expectError("E_UNSUPPORTED", T.invoke("hello.nothing"));
  },
  async bytesRoundTrip() {
    const n = 1 << 20;
    const a = new Uint8Array(n);
    for (let i = 0; i < n; i++) a[i] = (i * 31 + 7) & 255;
    const r = await T.invoke("hello.reverse", {}, { body: a, binary: true });
    if (!(r instanceof Uint8Array) || r.length !== n) throw new Error("length " + r.length);
    for (let i = 0; i < n; i += 997) if (r[i] !== a[n - 1 - i]) throw new Error("byte " + i);
  },
  async bytesNeedByteChannel() {
    await expectError("E_UNSUPPORTED", T.invoke("hello.reverse"));
  },
  async cancel() {
    const before = await T.invoke("hello.cancelled");
    const ac = new AbortController();
    const p = T.invoke("hello.sleep", { ms: 5000 }, { signal: ac.signal });
    await sleep(50);
    ac.abort();
    await expectError("E_CANCELLED", p);
    for (let i = 0; i < 100; i++) {
      if ((await T.invoke("hello.cancelled")) > before) return;
      await sleep(10);
    }
    throw new Error("native handler never saw the cancellation");
  },
  async timeout() {
    await expectError("E_TIMEOUT", T.invoke("hello.sleep", { ms: 3000 }, { timeoutMs: 100 }));
  },
  async parallelCalls() {
    const ps = [];
    for (let i = 0; i < 500; i++) ps.push(T.invoke("hello.greet", { name: "n" + i }));
    const rs = await Promise.all(ps);
    rs.forEach((r, i) => {
      if (r.message !== "Hello, n" + i + "!") throw new Error("mismatch at " + i);
    });
  },
  async events() {
    const got = new Promise((resolve) => {
      const off = T.on("pong", (p) => {
        off();
        resolve(p);
      });
    });
    await T.emit("ping", { n: 42, s: " " });
    const p = await Promise.race([got, sleep(2000).then(() => null)]);
    if (!p || p.n !== 42 || p.s !== " ") throw new Error("pong " + JSON.stringify(p));
  },
  async noEval() {
    let blocked = false;
    try {
      // eslint-disable-next-line no-eval
      eval("1");
    } catch (e) {
      blocked = true;
    }
    if (!blocked) {
      let fn = "blocked";
      try {
        fn = String(new Function("return 1")());
      } catch (e) {
        /* blocked */
      }
      const meta = document.querySelector('meta[http-equiv="Content-Security-Policy"]');
      throw new Error("CSP allowed eval (Function: " + fn + ", meta: " + (meta ? meta.content : "none") + ")");
    }
  },
  async noRemoteFetch() {
    let blocked = false;
    try {
      await fetch("https://example.com/");
    } catch (e) {
      blocked = true;
    }
    if (!blocked) throw new Error("CSP allowed a remote fetch");
  },
  async noPopups() {
    if (window.open("https://example.com/") !== null) throw new Error("popup opened");
  },
  async noExternalNavigation() {
    let frameBlocked = false;
    const onViolation = (e) => {
      if (/^(frame|child|default)-src/.test(e.effectiveDirective || e.violatedDirective)) frameBlocked = true;
    };
    document.addEventListener("securitypolicyviolation", onViolation);
    const frame = document.createElement("iframe");
    frame.src = "https://example.com/";
    document.body.appendChild(frame);
    location.href = "https://example.com/";
    await sleep(300);
    if (location.origin !== home) throw new Error("navigated away");
    let inside = "";
    try {
      inside = frame.contentWindow.location.href;
    } catch (e) {
      inside = "cross-origin";
    }
    frame.remove();
    document.removeEventListener("securitypolicyviolation", onViolation);
    // WebKit leaves a blocked frame on about:blank; Chromium shows an error
    // page from another origin, so "cross-origin" passes only when the CSP
    // reported the block.
    if (inside.startsWith("https:") || (inside === "cross-origin" && !frameBlocked))
      throw new Error("iframe loaded " + inside);
  },
  async bridgeIsFrozen() {
    try {
      window.__tureen = null;
    } catch (e) {
      /* strict mode throws, which is fine */
    }
    if (window.__tureen !== T || !Object.isFrozen(T)) throw new Error("bridge replaced");
  },
};

async function selftest() {
  const results = [];
  let ok = true;
  for (const [name, fn] of Object.entries(checks)) {
    // Progress for the log: a check that hangs shows up before the watchdog.
    T.invoke("test.log", { app: "hello", check: name }).catch(() => {});
    const t0 = performance.now();
    try {
      await fn();
      results.push({ name, ok: true, ms: Math.round(performance.now() - t0) });
    } catch (e) {
      ok = false;
      results.push({ name, ok: false, error: String((e && e.message) || e) });
    }
  }
  await T.invoke("test.report", { app: "hello", ok, results, userAgent: navigator.userAgent });
}
if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
