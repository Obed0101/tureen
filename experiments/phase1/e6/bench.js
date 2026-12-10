// E6 page script: JSON vs CBOR vs raw bytes for IPC payloads, inside the
// system WebView. Bundled with cbor-x by esbuild into page.html.
import { Encoder } from "cbor-x";

const cbor = new Encoder({ useRecords: false, mapsAsObjects: true });
const ctl = (m) => window.webkit.messageHandlers.ctl.postMessage(m);
const send = { json: (x) => window.webkit.messageHandlers.json.postMessage(x),
               cbor: (x) => window.webkit.messageHandlers.cbor.postMessage(x),
               raw: (x) => window.webkit.messageHandlers.raw.postMessage(x) };

const post = (f, body) => fetch(`tureen://app/ipc/${f}`, { method: "POST", body }).then((r) => r.text());

function rng(seed) { return () => (seed = (seed * 1103515245 + 12345) >>> 0) / 2 ** 32; }
const r = rng(42);
const blob = new Uint8Array(1 << 20).map(() => (r() * 256) | 0);
const payloads = {
  small: { id: 17, op: "fs.readTextFile", args: { path: "~/Documents/my-notes.txt", encoding: "utf8" } },
  listing: { id: 18, ok: true, value: Array.from({ length: 1000 }, (_, i) => ({
    name: `file-${i}-${(r() * 1e6) | 0}.txt`, size: (r() * 1e7) | 0, mtime: 1.7e12 + ((r() * 1e9) | 0), dir: r() < 0.1 })) },
  floats: { id: 19, ok: true, value: Array.from({ length: 10000 }, () => r() * 1000) },
  blob: { id: 20, ok: true, value: blob },
};

const hasB64 = typeof Uint8Array.prototype.toBase64 === "function";
function toB64(u8) {
  if (hasB64) return u8.toBase64();
  let s = ""; for (let i = 0; i < u8.length; i += 0x8000) s += String.fromCharCode.apply(null, u8.subarray(i, i + 0x8000));
  return btoa(s);
}
function fromB64(s) {
  if (typeof Uint8Array.fromBase64 === "function") return Uint8Array.fromBase64(s);
  const b = atob(s); const u = new Uint8Array(b.length); for (let i = 0; i < b.length; i++) u[i] = b.charCodeAt(i); return u;
}
// JSON has no bytes: binary values travel as base64 strings.
const jsonEnc = (p) => JSON.stringify(p, (k, v) => (v instanceof Uint8Array ? { $b64: toB64(v) } : v));
const jsonDec = (s) => JSON.parse(s, (k, v) => (v && typeof v === "object" && "$b64" in v ? fromB64(v.$b64) : v));

// performance.now() is coarsened (~1 ms): time a loop for at least 200 ms.
async function per(fn) {
  for (let i = 0; i < 3; i++) await fn();
  let n = 0; const t0 = performance.now();
  do { await fn(); n++; } while (performance.now() - t0 < 200 || n < 5);
  return ((performance.now() - t0) * 1000) / n;
}

async function main() {
  const out = { base64_builtin: hasB64, engine: navigator.userAgent, results: [] };
  for (const [name, p] of Object.entries(payloads)) {
    const formats = name === "blob" ? ["json", "cbor", "raw"] : ["json", "cbor"];
    for (const f of formats) {
      let enc, dec, wire;
      if (f === "json") { enc = () => jsonEnc(p); wire = enc(); dec = () => jsonDec(wire); }
      else if (f === "cbor") { enc = () => cbor.encode(p); wire = enc(); dec = () => cbor.decode(wire); }
      else { enc = () => p.value; wire = p.value; dec = () => wire; }
      const size = typeof wire === "string" ? new TextEncoder().encode(wire).length : wire.byteLength;
      const res = { payload: name, format: f, bytes: size,
        encode_us: await per(enc), decode_us: await per(dec) };
      // Two transports: script message (string or structured clone) and a
      // fetch POST body on the custom scheme. Native decode time per phase.
      await ctl(`phase:${name}/${f}/message`);
      res.roundtrip_us = await per(() => send[f](enc()));
      await ctl(`phase:${name}/${f}/fetch`);
      try { res.fetch_roundtrip_us = await per(() => post(f, enc())); }
      catch (e) { res.fetch_error = String(e); }
      await ctl("phase:idle");
      out.results.push(res);
    }
  }
  await ctl("result:" + JSON.stringify(out));
  await ctl("done");
}
requestAnimationFrame(() => requestAnimationFrame(() => main().catch((e) => ctl("result:" + JSON.stringify({ error: String(e) })).then(() => ctl("done")))));
