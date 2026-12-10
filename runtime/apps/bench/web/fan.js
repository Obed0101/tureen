"use strict";
// Receives "fan" events. For each event it records the one-way latency on
// the synchronized clock and acknowledges it so native can time the
// event → acknowledgement round trip on its own clock.
const T = window.__tureen;
const lat = [];
let last = -1;
let gaps = 0;
let offset = 0;
let sync = null;
benchClock.syncClock().then((s) => {
  sync = s;
  offset = s.offset;
});
T.on("fan", (p) => {
  T.invoke("bench.fanAck", { us: p.us });
  lat.push(performance.now() - (p.us / 1000 - offset));
  if (p.seq !== last + 1) gaps += p.seq - last - 1;
  last = p.seq;
});
T.on("fanDone", async () => {
  await T.invoke("bench.fanReport", {
    received: lat.length,
    gaps,
    syncRttMs: sync ? Math.round(sync.rtt * 1000) / 1000 : null,
    latencies: lat.map((x) => Math.round(x * 1000) / 1000),
  });
});
