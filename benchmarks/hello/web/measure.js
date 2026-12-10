// Report the page timestamp, not the time the native host receives the mark.
function mark(kind, timestamp) {
  const message = "BENCH_" + kind + " " + timestamp;
  if (window.__TAURI_INTERNALS__) window.__TAURI_INTERNALS__.invoke("record", {message});
  else console.log(message);
}
addEventListener("load", () => mark("LOAD", performance.timeOrigin + performance.now()));
if (PerformanceObserver.supportedEntryTypes.includes("paint")) {
  new PerformanceObserver(list => {
    for (const entry of list.getEntriesByName("first-contentful-paint"))
      mark("FCP", performance.timeOrigin + entry.startTime);
  }).observe({type: "paint", buffered: true});
}
