"use strict";
// IPC workloads of specs/BENCHMARK_METHODOLOGY.md#ipc, measured in the page
// with performance.now(). Warm-up iterations are not recorded. Engines
// coarsen performance.now() unless the page is cross-origin isolated, so
// the run records the timer resolution and also measures what it can on
// the native clock or in batches.
const T = window.__tureen;
const out = document.getElementById("out");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let offset = 0; // native ms − page ms, from benchClock.syncClock()

function pct(sorted, p) {
  const i = Math.min(sorted.length - 1, Math.max(0, Math.ceil((p / 100) * sorted.length) - 1));
  return Math.round(sorted[i] * 1000) / 1000;
}
function summary(samples) {
  const s = samples.slice().sort((a, b) => a - b);
  return { n: s.length, min: pct(s, 0), p50: pct(s, 50), p95: pct(s, 95), p99: pct(s, 99), max: pct(s, 100) };
}
async function sequential(n, warmup, fn) {
  for (let i = 0; i < warmup; i++) await fn();
  const samples = [];
  for (let i = 0; i < n; i++) {
    const t0 = performance.now();
    await fn();
    samples.push(performance.now() - t0);
  }
  return summary(samples);
}
function jsonOf(bytes) {
  // {"s":"xxxx"} whose JSON text is `bytes` long.
  return { s: "x".repeat(Math.max(0, bytes - 8)) };
}

async function roundTrip() {
  const payload = jsonOf(64);
  return sequential(10000, 500, () => T.invoke("bench.echo", payload));
}

// 100 batches of 100 sequential calls: the mean per call of each batch is
// accurate even with a coarse timer.
async function roundTripBatches() {
  const payload = jsonOf(64);
  for (let i = 0; i < 500; i++) await T.invoke("bench.echo", payload);
  const samples = [];
  for (let b = 0; b < 100; b++) {
    const t0 = performance.now();
    for (let i = 0; i < 100; i++) await T.invoke("bench.echo", payload);
    samples.push((performance.now() - t0) / 100);
  }
  return summary(samples);
}

async function jsonThroughput() {
  const payload = jsonOf(1024);
  const total = 20000;
  let started = 0;
  const worker = async () => {
    while (started < total) {
      started++;
      await T.invoke("bench.echo", payload);
    }
  };
  await Promise.all(Array.from({ length: 64 }, worker)); // warm-up round
  started = 0;
  const t0 = performance.now();
  await Promise.all(Array.from({ length: 64 }, worker));
  const ms = performance.now() - t0;
  return { calls: total, inFlight: 64, payloadBytes: 1024, ms: Math.round(ms), callsPerSec: Math.round((total / ms) * 1000) };
}

async function nativeToJs() {
  const bytes = 100 * 1000 * 1000;
  const id = await T.invoke("bench.stream", { bytes });
  const reader = T.stream(id).getReader();
  const t0 = performance.now();
  let n = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    n += value.length;
  }
  const ms = performance.now() - t0;
  if (n !== bytes) throw new Error("received " + n);
  return { bytes, ms: Math.round(ms), mbPerSec: Math.round((bytes / 1e6 / ms) * 1000) };
}

async function jsToNative() {
  const chunk = new Uint8Array(1000 * 1000);
  const count = 100;
  await T.invoke("bench.sink", {}, { body: chunk });
  const t0 = performance.now();
  for (let i = 0; i < count; i++) await T.invoke("bench.sink", {}, { body: chunk });
  const ms = performance.now() - t0;
  return { bytes: chunk.length * count, chunkBytes: chunk.length, ms: Math.round(ms), mbPerSec: Math.round((chunk.length * count / 1e6 / ms) * 1000) };
}

async function fanOut() {
  await T.invoke("bench.openWindows", { count: 4 });
  await sleep(3000); // let the windows load
  const lat = [];
  let last = -1;
  let gaps = 0;
  const off = T.on("fan", (p) => {
    T.invoke("bench.fanAck", { us: p.us });
    lat.push(performance.now() - (p.us / 1000 - offset));
    if (p.seq !== last + 1) gaps += p.seq - last - 1;
    last = p.seq;
  });
  const count = 3000; // 1000 events/s for 3 s
  await T.invoke("bench.fanout", { count });
  await sleep(count + 2000);
  off();
  await T.invoke("bench.fanout", { count: 0 }); // "fanDone": the extra windows report
  return { windows: [{ received: lat.length, gaps, latencies: lat }], count };
}

async function backpressure() {
  const before = await T.invoke("bench.rss");
  const id = await T.invoke("bench.stream", { bytes: 64 << 20 });
  const reader = T.stream(id).getReader();
  let peak = before;
  let n = 0;
  let chunks = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    n += value.length;
    if (++chunks % 64 === 0) {
      await sleep(20); // consumer slower than producer
      peak = Math.max(peak, await T.invoke("bench.rss"));
    }
  }
  const after = await T.invoke("bench.rss");
  return { streamedBytes: n, rssBeforeKiB: before, rssPeakKiB: peak, rssAfterKiB: after, growthKiB: peak - before };
}

async function cancellation() {
  const samples = [];
  for (let i = 0; i < 40; i++) {
    const ac = new AbortController();
    const p = T.invoke("bench.spin", {}, { signal: ac.signal }).catch((e) => e);
    await sleep(5);
    T.invoke("bench.cancelMark");
    ac.abort();
    await p;
    let seen = 0;
    for (let k = 0; k < 200 && !seen; k++) {
      seen = await T.invoke("bench.cancelSeen");
      if (!seen) await sleep(1);
    }
    if (i >= 10 && seen) samples.push(seen / 1000); // first 10 are warm-up
  }
  return summary(samples);
}

async function bench() {
  const r = {};
  r.timer = { resolutionMs: benchClock.resolutionMs(), crossOriginIsolated: !!window.crossOriginIsolated };
  const sync = await benchClock.syncClock();
  offset = sync.offset;
  r.timer.syncRttMs = Math.round(sync.rtt * 1000) / 1000;
  r.roundTrip64B = await roundTrip();
  r.roundTrip64BBatchMean = await roundTripBatches();
  r.jsonThroughput1KB = await jsonThroughput();
  r.binaryNativeToJs = await nativeToJs();
  r.binaryJsToNative = await jsToNative();
  r.backpressure = await backpressure();
  r.cancellation = await cancellation();
  const fan = await fanOut();
  r.fanOut = fan;
  return r;
}

async function main() {
  const results = await bench();
  // Collect the extra windows' samples.
  await sleep(500);
  const reports = await T.invoke("bench.fanReports");
  const acks = await T.invoke("bench.fanAcks");
  results.fanOut.windows = results.fanOut.windows.concat(reports);
  const all = [].concat(...results.fanOut.windows.map((w) => w.latencies));
  results.fanOut = {
    windows: results.fanOut.windows.length,
    sentPerWindow: results.fanOut.count,
    received: results.fanOut.windows.map((w) => w.received),
    gaps: results.fanOut.windows.map((w) => w.gaps),
    syncRttMs: results.fanOut.windows.map((w) => (w.syncRttMs === undefined ? results.timer.syncRttMs : w.syncRttMs)),
    latencyMs: summary(all),
    ackRoundTripMs: summary([].concat(...acks).map((us) => us / 1000)),
    acks: acks.map((a) => a.length),
  };
  out.textContent = JSON.stringify(results, null, 2);
  if (new URLSearchParams(location.search).get("selftest") === "1") {
    await T.invoke("test.report", { app: "bench", ok: true, bench: results, userAgent: navigator.userAgent });
  }
}
main().catch(async (e) => {
  out.textContent = String(e);
  await T.invoke("test.report", { app: "bench", ok: false, error: String((e && e.stack) || e) });
});
