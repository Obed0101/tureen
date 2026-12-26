// Exercise the document-start transport with no WebView, emulator or SDK.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const path = require("node:path");

async function main() {
  let receive;
  const sent = [];
  const android = {
    addEventListener(type, listener) { assert.equal(type, "message"); receive = listener; },
    postMessage(text) { sent.push(text); },
  };
  const window = { tureenAndroid: android };
  vm.runInNewContext(fs.readFileSync(path.join(__dirname, "../src/js/bridge.js"), "utf8"), {
    window, document: { addEventListener() {} },
  });
  assert.deepEqual(sent.splice(0), ["ready"]);
  const api = window.__tureen;
  const first = api.invoke("app.getInfo");
  const second = api.invoke("os.info");
  assert.equal(sent.length, 2);
  for (const frame of sent.reverse()) {
    const i = frame.indexOf(":");
    const request = JSON.parse(frame.slice(i + 1));
    receive({ data: frame.slice(0, i + 1) + JSON.stringify({
      k: "result", id: request.id, ok: true, value: request.op,
    }) });
  }
  assert.deepEqual(await Promise.all([first, second]), ["app.getInfo", "os.info"]);
  let payload;
  api.on("notice", (p) => { payload = p; });
  receive({ data: 'event:{"k":"event","name":"notice","payload":"hello"}' });
  assert.equal(payload, "hello");
  assert.throws(() => api.stream(1), { code: "E_UNSUPPORTED" });
  await assert.rejects(api.invoke("test.bytes", {}, { binary: true }), { code: "E_UNSUPPORTED" });
  console.log("Android bridge correlation, events and unsupported byte channel: passed");
}
main().catch((error) => { console.error(error); process.exitCode = 1; });
