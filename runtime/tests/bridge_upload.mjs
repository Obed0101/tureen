// Page bridge JS-to-native input stream transport without a browser.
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

function load(fetchImpl, onMessage, globals = {}) {
  const window = {
    webkit: { messageHandlers: { tureen: { postMessage: (text) => onMessage(text) } } },
  };
  const sandbox = {
    window,
    document: { addEventListener() {} },
    console, setTimeout, clearTimeout, Map, Set, Number, Object, Promise, JSON, String, Array,
    TypeError, Uint8Array, ArrayBuffer, Blob, ReadableStream, Response,
    fetch: fetchImpl,
    encodeURIComponent,
    ...globals,
  };
  vm.createContext(sandbox);
  vm.runInContext(source, sandbox, { filename: "bridge.js" });
  return window;
}

const tick = () => new Promise((r) => setTimeout(r, 5));

test("input stream uploads per-pull chunks and preserves binary bytes", async () => {
  let resolveCall;
  const sent = [];
  const posts = [];
  const pulls = [];
  const bytes = new Uint8Array(9000).map((_, i) => [0, 13, 10, 26, 255, 1, 2, 3, i & 255][i % 9]);
  const window = load(async (url, init) => {
    posts.push({ url, body: new Uint8Array(init.body) });
    return new Response(null, { status: 204 });
  }, (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") {
      return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: { bytes: bytes.length } })); });
    }
    return Promise.resolve("null");
  });
  const stream = new ReadableStream({
    pull(controller) {
      pulls.push(pulls.length);
      if (pulls.length === 1) controller.enqueue(bytes.slice(0, 3000));
      else if (pulls.length === 2) controller.enqueue(bytes.slice(3000, 8000));
      else if (pulls.length === 3) controller.enqueue(bytes.slice(8000));
      else controller.close();
    },
  }, { highWaterMark: 0 });
  const call = window.__tureen.invoke("echo.upload", { mode: "sink" }, { streams: { data: stream } });
  await tick();
  const envelope = sent.find((m) => m.k === "call");
  assert.deepEqual(Array.from(envelope.streams), ["data"]);
  assert.equal(pulls.length, 0, "stream is not pulled before native demand");
  // Each native pull produces exactly one bounded POST (chunkBytes 4096 splits chunks).
  window.__tureen_recv({ k: "upload-pull", call: envelope.id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(posts.length, 1);
  assert.equal(posts[0].body.length, 3000);
  assert.equal(pulls.length, 1);
  window.__tureen_recv({ k: "upload-pull", call: envelope.id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(posts.length, 2);
  assert.equal(posts[1].body.length, 4096);
  assert.equal(pulls.length, 2);
  // No extra POSTs between demands (backpressure).
  await tick();
  assert.equal(posts.length, 2);
  for (let round = 0; round < 8 && posts.length < 5; round++) {
    window.__tureen_recv({ k: "upload-pull", call: envelope.id, port: "data", chunkBytes: 4096 });
    await tick();
  }
  const all = Buffer.concat(posts.map((p) => Buffer.from(p.body)));
  assert.deepEqual(Array.from(all), Array.from(bytes));
  const last = posts[posts.length - 1];
  assert.ok(last.url.includes("seq=" + (posts.length - 1) + "&last=1"));
  assert.equal(last.body.length, 0);
  resolveCall();
  assert.deepEqual(await call, { bytes: 9000 });
});

test("ArrayBuffer, typed arrays and Blobs are accepted input sources", async () => {
  for (const [name, value] of [
    ["arraybuffer", new Uint8Array([1, 2, 3, 4]).buffer],
    ["view", new Uint8Array([9, 8, 7, 6, 5]).subarray(1, 4)],
    ["blob", new Blob([new Uint8Array([4, 3, 2, 1])])],
  ]) {
    let resolveCall;
    const sent = [];
    const posts = [];
    const window = load(async (url, init) => {
      posts.push({ url, body: new Uint8Array(init.body) });
      return new Response(null, { status: 204 });
    }, (text) => {
      const msg = JSON.parse(text);
      sent.push(msg);
      if (msg.k === "call") {
        return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
      }
      return Promise.resolve("null");
    });
    const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: value } });
    await tick();
    const envelope = sent.find((m) => m.k === "call");
    for (let i = 0; i < 4; i++) {
      window.__tureen_recv({ k: "upload-pull", call: envelope.id, port: "data", chunkBytes: 64 });
      await tick();
    }
    const all = Buffer.concat(posts.map((p) => Buffer.from(p.body)));
    const expect = name === "arraybuffer" ? [1, 2, 3, 4] : name === "view" ? [8, 7, 6] : [4, 3, 2, 1];
    assert.deepEqual(Array.from(all), expect, name);
    assert.ok(posts[posts.length - 1].url.includes("last=1"));
    resolveCall();
    await call;
  }
});

test("upload abort and AbortSignal cancel the page source and reject", async () => {
  let readerCancelled = false;
  let resolveCall;
  const sent = [];
  const window = load(async () => new Response(null, { status: 204 }), (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  });
  const source = new ReadableStream({
    pull(c) { c.enqueue(new Uint8Array([1, 2, 3, 4])); },
    cancel() { readerCancelled = true; },
  }, { highWaterMark: 0 });
  const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: source } });
  await tick();
  const id = sent.find((m) => m.k === "call").id;
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4 });
  await tick();
  window.__tureen_recv({ k: "upload-abort", call: id, port: "data", code: "E_CANCELLED" });
  await tick();
  assert.equal(readerCancelled, true);
  resolveCall();
  await call;
  // AbortSignal rejects immediately and stops the reader.
  let cancel2 = false;
  const src2 = new ReadableStream({
    pull(c) { c.enqueue(new Uint8Array([5, 6, 7, 8])); },
    cancel() { cancel2 = true; },
  }, { highWaterMark: 0 });
  const ac = new AbortController();
  const call2 = window.__tureen.invoke("echo.upload", {}, { streams: { data: src2 }, signal: ac.signal });
  await tick();
  ac.abort();
  await assert.rejects(() => call2, (e) => e.code === "E_CANCELLED");
  await tick();
  assert.equal(cancel2, true);
});

test("source errors and failed uploads report upload-error", async () => {
  let resolveCall;
  const sent = [];
  let status = 204;
  const window = load(async () => new Response(null, { status }), (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  });
  const failing = new ReadableStream({
    pull(c) { c.error(new Error("disk gone")); },
  }, { highWaterMark: 0 });
  const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: failing } });
  await tick();
  const envelope = sent.find((m) => m.k === "call");
  window.__tureen_recv({ k: "upload-pull", call: envelope.id, port: "data", chunkBytes: 4 });
  await tick();
  const err = sent.find((m) => m.k === "upload-error");
  assert.ok(err);
  assert.equal(err.id, envelope.id);
  assert.equal(err.port, "data");
  assert.equal(err.code, "E_IO");
  resolveCall();
  await call;
  // HTTP failure status (413) reports E_LIMIT once.
  sent.length = 0;
  status = 413;
  let cancelled413 = false;
  const src = new ReadableStream({
    pull(c) { c.enqueue(new Uint8Array([1, 2, 3, 4])); },
    cancel() { cancelled413 = true; },
  }, { highWaterMark: 0 });
  const call2 = window.__tureen.invoke("echo.upload", {}, { streams: { data: src } });
  await tick();
  const env2 = sent.find((m) => m.k === "call");
  window.__tureen_recv({ k: "upload-pull", call: env2.id, port: "data", chunkBytes: 4 });
  await tick();
  await tick();
  const err2 = sent.find((m) => m.k === "upload-error");
  assert.ok(err2);
  assert.equal(err2.code, "E_LIMIT");
  assert.equal(cancelled413, true, "source.cancel() must run on HTTP 413");
  assert.equal(src.locked, false, "HTTP 413 must release the source reader lock");
  resolveCall();
  await call2;
});

test("a pull arriving before the prior POST response resolves is queued", async () => {
  const resolvers = [];
  const sent = [];
  const bodies = [];
  let resolveCall;
  const window = load((url, init) => {
    bodies.push(Buffer.from(init.body).toString("hex"));
    return new Promise((resolve) => resolvers.push(resolve));
  }, (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  });
  const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: new Uint8Array([7, 8, 9]) } });
  await tick();
  const id = sent.find((m) => m.k === "call").id;
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(bodies.length, 1);
  assert.equal(bodies[0], "070809");
  // Native grants the next credit before the first POST promise resolves.
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(bodies.length, 1, "second POST waits for the first response");
  resolvers[0](new Response(null, { status: 204 }));
  await tick();
  await tick();
  assert.equal(bodies.length, 2);
  assert.equal(bodies[1], "");
  resolvers[1](new Response(null, { status: 204 }));
  await tick();
  resolveCall();
  await call;
});

test("empty source chunks are skipped and never sent as zero non-LAST frames", async () => {
  let resolveCall;
  const sent = [];
  const posts = [];
  const window = load(async (url, init) => {
    posts.push({ url, body: new Uint8Array(init.body) });
    return new Response(null, { status: 204 });
  }, (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  });
  let pulls = 0;
  const source = new ReadableStream({
    pull(c) {
      pulls++;
      if (pulls <= 3) c.enqueue(new Uint8Array(0));
      else if (pulls === 4) c.enqueue(new Uint8Array([1, 2, 3]));
      else c.close();
    },
  }, { highWaterMark: 0 });
  const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: source } });
  await tick();
  const id = sent.find((m) => m.k === "call").id;
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(posts.length, 1);
  assert.equal(posts[0].body.length, 3);
  assert.ok(posts[0].url.includes("last=0"));
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.equal(posts.length, 2);
  assert.equal(posts[1].body.length, 0);
  assert.ok(posts[1].url.includes("last=1"));
  for (const post of posts.slice(0, -1)) assert.notEqual(post.body.length, 0, "zero non-LAST frame");
  resolveCall();
  await call;
});

test("an endless empty source reports a clear limit error", async () => {
  let resolveCall;
  const sent = [];
  const window = load(async () => new Response(null, { status: 204 }), (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  });
  const source = new ReadableStream({ pull(c) { c.enqueue(new Uint8Array(0)); } }, { highWaterMark: 0 });
  const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: source } });
  await tick();
  const id = sent.find((m) => m.k === "call").id;
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  for (let i = 0; i < 100 && !sent.some((m) => m.k === "upload-error"); i++) await tick();
  const err = sent.find((m) => m.k === "upload-error");
  assert.ok(err);
  assert.equal(err.code, "E_LIMIT");
  resolveCall();
  await call;
});

test("upload HTTP 409 is reported while 410 is silent, both cancel the source", async () => {
  for (const [status, expectError] of [[409, "E_BUSY"], [410, null]]) {
    let resolveCall;
    let cancelled = false;
    const sent = [];
    const window = load(async () => new Response(null, { status }), (text) => {
      const msg = JSON.parse(text);
      sent.push(msg);
      if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
      return Promise.resolve("null");
    });
    const source = new ReadableStream({
      pull(c) { c.enqueue(new Uint8Array([1])); },
      cancel() { cancelled = true; },
    }, { highWaterMark: 0 });
    const call = window.__tureen.invoke("echo.upload", {}, { streams: { data: source } });
    await tick();
    const id = sent.find((m) => m.k === "call").id;
    window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
    await tick();
    await tick();
    const err = sent.find((m) => m.k === "upload-error");
    if (expectError) {
      assert.ok(err, "expected upload-error for " + status);
      assert.equal(err.code, expectError);
    } else {
      assert.equal(err, undefined, "410 should be silent");
    }
    assert.equal(cancelled, true, "source.cancel() must run on HTTP " + status);
    assert.equal(source.locked, false, "HTTP failure must release the source reader lock");
    resolveCall();
    await call;
  }
});

test("dev origin uses the token-protected loopback base and window token header", async () => {
  const token = "0123456789abcdef0123456789abcdef";
  const seen = [];
  let resolveCall;
  const sent = [];
  const window = load(async (url, init) => {
    seen.push({ url, headers: init.headers || {} });
    if (url.includes("/upload?")) return new Response(null, { status: 204 });
    if (url.includes("/call?")) return new Response(new Uint8Array([9]), { status: 200, headers: { "x-tureen-ok": "1" } });
    return new Response(new Uint8Array([9]), { status: 200, headers: { "x-tureen-last": "1" } });
  }, (text) => {
    const msg = JSON.parse(text);
    sent.push(msg);
    if (msg.k === "call") return new Promise((resolve) => { resolveCall = () => resolve(JSON.stringify({ k: "result", id: msg.id, ok: true, value: {} })); });
    return Promise.resolve("null");
  }, {
    __TUREEN_DEV_ASSET_ORIGIN: "http://127.0.0.1:4321",
    __TUREEN_DEV_ASSET_TOKEN: token,
    __TUREEN_WINDOW_TOKEN: "window-route-token",
  });
  const call = window.__tureen.invoke("hello.upload", {}, { streams: { data: new Uint8Array([1]) } });
  await tick();
  const id = sent.find((m) => m.k === "call").id;
  window.__tureen_recv({ k: "upload-pull", call: id, port: "data", chunkBytes: 4096 });
  await tick();
  assert.ok(seen[0].url.startsWith(`http://127.0.0.1:4321/${token}/__tureen/upload?`));
  assert.equal(seen[0].headers["X-Tureen-Window-Token"], "window-route-token");
  resolveCall();
  await call;
  // Output stream pulls use the same dev base and window token header.
  const reader = window.__tureen.stream(3).getReader();
  const chunk = await reader.read();
  assert.deepEqual(Array.from(chunk.value), [9]);
  assert.ok(seen[1].url.startsWith(`http://127.0.0.1:4321/${token}/__tureen/stream/3/0?ack=0`));
  assert.equal(seen[1].headers["X-Tureen-Window-Token"], "window-route-token");
  // Byte-channel binary call uses the dev base and header too.
  seen.length = 0;
  const bin = await window.__tureen.invoke("hello.reverse", {}, { body: new Uint8Array([1]), binary: true });
  assert.deepEqual(Array.from(bin), [9]);
  assert.ok(seen[0].url.startsWith(`http://127.0.0.1:4321/${token}/__tureen/call?env=`));
  assert.equal(seen[0].headers["X-Tureen-Window-Token"], "window-route-token");
});
