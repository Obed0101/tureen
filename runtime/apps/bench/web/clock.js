"use strict";
// Shared timing helpers for the bench pages.
// syncClock() maps the native monotonic clock (bench.clock, microseconds)
// onto performance.now(): it keeps the sample with the smallest round trip
// and assumes the native read happened at its midpoint. The error is at most
// half that round trip plus the page timer resolution.
window.benchClock = (() => {
  const T = window.__tureen;
  function resolutionMs() {
    let best = Infinity;
    for (let i = 0; i < 50; i++) {
      const a = performance.now();
      let b = a;
      while (b === a) b = performance.now();
      best = Math.min(best, b - a);
    }
    return Math.round(best * 1000) / 1000;
  }
  async function syncClock(samples = 50) {
    let best = { rtt: Infinity, offset: 0 };
    for (let i = 0; i < samples; i++) {
      const t0 = performance.now();
      const us = await T.invoke("bench.clock");
      const t1 = performance.now();
      if (t1 - t0 < best.rtt) best = { rtt: t1 - t0, offset: us / 1000 - (t0 + t1) / 2 };
    }
    return best;
  }
  return { resolutionMs, syncClock };
})();
