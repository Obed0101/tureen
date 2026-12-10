"use strict";
// Runs in "editor-*" windows, which may only emit "editor:*" events.
const T = window.__tureen;
async function attempt(op, args) {
  try {
    await T.invoke(op, args);
    return { code: "OK" };
  } catch (e) {
    return { code: e.code, reason: e.details && e.details.reason };
  }
}
(async () => {
  const list = await attempt("window.list", {});
  const foreignEvent = await attempt("event.emit", { name: "app:spoof" });
  await T.invoke("event.emit", { name: "editor:report", payload: { list, foreignEvent } });
})();
