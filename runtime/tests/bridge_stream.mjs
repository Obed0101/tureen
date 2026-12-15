// Page bridge stream error mapping (408/410/429/502/506) without a browser.
import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import vm from "node:vm";
import path from "node:path";
import { fileURLToPath } from "node:url";

const source = fs.readFileSync(
  path.join(path.dirname(fileURLToPath(import.meta.url)), "../src/js/bridge.js"),
  "utf8",
);

function load(fetchImpl, wk) {
  const window = { webkit: { messageHandlers: { tureen: { postMessage: (t) => wk(t) } } } };
  const sandbox = {
    window,
    document: { addEventListener() {} },
    console, setTimeout, clearTimeout, Map, Number, Object, Promise, JSON, String, Array, TypeError,
    Uint8Array, ArrayBuffer, Blob: class {}, ReadableStream,
    fetch: fetchImpl,
  };
  vm.createContext(sandbox);
  vm.runInContext(source, sandbox, { filename: "bridge.js" });
  return window.__tureen;
}

for (const [status, code] of [[408, "E_TIMEOUT"], [410, "E_CANCELLED"], [429, "E_LIMIT"],
                              [502, "E_PLUGIN_CRASHED"], [506, "E_PROTOCOL"], [500, "E_INTERNAL"]]) {
  test(`stream status ${status} maps to ${code}`, async () => {
    const api = load(async () => new Response("closed", { status }), () => "null");
    const reader = api.stream(1).getReader();
    await assert.rejects(() => reader.read(), (e) => e.code === code);
  });
}

test("stream delivers chunks until x-tureen-last", async () => {
  const calls = [];
  const api = load(async (url) => {
    calls.push(url);
    const last = calls.length === 2;
    return new Response(new Uint8Array([1, 2, 3]), {
      status: 200, headers: last ? { "x-tureen-last": "1" } : {},
    });
  }, () => "null");
  const reader = api.stream(7).getReader();
  const a = await reader.read();
  assert.equal(a.value.length, 3);
  const b = await reader.read();
  assert.equal(b.value.length, 3);
  const c = await reader.read();
  assert.equal(c.done, true);
  assert.ok(calls[0].includes("/__tureen/stream/7/0?ack=0"));
  assert.ok(calls[1].includes("/__tureen/stream/7/1?ack=1"));
});
