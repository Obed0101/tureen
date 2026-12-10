"use strict";
const T = window.__tureen;
const out = document.getElementById("out");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// Reads a stream and checks every byte against the pattern.
async function readAll(id, stopAfter) {
  const reader = T.stream(id).getReader();
  let n = 0;
  let chunks = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    for (let i = 0; i < value.length; i++) {
      if (value[i] !== (((n + i) * 31 + 7) & 255)) throw new Error("bad byte at " + (n + i));
    }
    n += value.length;
    chunks++;
    if (stopAfter && n >= stopAfter) {
      await reader.cancel();
      break;
    }
  }
  return { bytes: n, chunks };
}

async function measure(bytes) {
  const { id } = await T.invoke("stream.open", { bytes });
  const t0 = performance.now();
  const r = await readAll(id);
  const ms = performance.now() - t0;
  if (r.bytes !== bytes) throw new Error("read " + r.bytes + " of " + bytes);
  return { bytes, chunks: r.chunks, ms: Math.round(ms), mibPerSec: Math.round((bytes / 1048576 / ms) * 1000) };
}

document.getElementById("go").addEventListener("click", async () => {
  const r = await measure(64 << 20);
  out.textContent = r.mibPerSec + " MiB/s";
});

const checks = {
  async empty() {
    const r = await measure(0);
    if (r.chunks !== 1) throw new Error("empty stream has " + r.chunks + " chunks");
  },
  async small() {
    await measure(1000);
  },
  async exactChunks() {
    await measure(4 * 65536);
  },
  async large16MiB() {
    return measure(16 << 20);
  },
  async large256MiB() {
    return measure(256 << 20);
  },
  async cancelMidway() {
    const { id } = await T.invoke("stream.open", { bytes: 64 << 20 });
    await readAll(id, 1 << 20);
    for (let i = 0; i < 100; i++) {
      if ((await T.invoke("stream.stats")).open === 0) return;
      await sleep(10);
    }
    throw new Error("stream still open after cancel");
  },
  async creditViolation() {
    const { id } = await T.invoke("stream.open", { bytes: 1 << 20, delayMs: 5 });
    const res = await fetch("/__tureen/stream/" + id + "/10?ack=0");
    if (res.status !== 429) throw new Error("status " + res.status);
    await readAll(id);
  },
  async slowProducer() {
    const { id } = await T.invoke("stream.open", { bytes: 20 * 65536, delayMs: 20 });
    await readAll(id);
  },
  async parallelStreams() {
    const ids = await Promise.all([1, 2, 3, 4, 5, 6, 7, 8].map(() => T.invoke("stream.open", { bytes: 4 << 20 })));
    await Promise.all(ids.map((x) => readAll(x.id)));
  },
  async streamLimit() {
    const ids = [];
    let limited = false;
    try {
      for (let i = 0; i < 70; i++) ids.push((await T.invoke("stream.open", { bytes: 65536 })).id);
    } catch (e) {
      if (e.code !== "E_LIMIT") throw e;
      limited = true;
    }
    for (const id of ids) await readAll(id);
    if (!limited) throw new Error("opened 70 streams");
  },
  async noLeaks() {
    const s = await T.invoke("stream.stats");
    if (s.open !== 0) throw new Error(JSON.stringify(s));
    return s;
  },
};

async function selftest() {
  const results = [];
  let ok = true;
  for (const [name, fn] of Object.entries(checks)) {
    // Progress for the log: a check that hangs shows up before the watchdog.
    T.invoke("test.log", { app: "stream", check: name }).catch(() => {});
    const t0 = performance.now();
    try {
      const data = await fn();
      results.push({ name, ok: true, ms: Math.round(performance.now() - t0), data });
    } catch (e) {
      ok = false;
      results.push({ name, ok: false, error: String((e && e.message) || e) });
    }
  }
  await T.invoke("test.report", { app: "stream", ok, results, userAgent: navigator.userAgent });
}
if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
