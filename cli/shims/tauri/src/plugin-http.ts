// @module @tauri-apps/plugin-http
// @map fetch partial http:fetch Returns a Response built from http.fetch; bodies are buffered (maxBytes), no streaming; the URL must match capabilities[].scopes.http.
// @map ClientOptions partial - Type; connectTimeout and maxRedirections apply, proxy is ignored.
import { http } from "@tureen/api";
import { fromBase64, warnOnce } from "./internal.js";

export interface ClientOptions {
  maxRedirections?: number;
  connectTimeout?: number;
  proxy?: unknown;
  danger?: unknown;
}

type Method = "GET" | "HEAD" | "POST" | "PUT" | "PATCH" | "DELETE" | "OPTIONS";

export async function fetch(input: URL | Request | string, init?: RequestInit & ClientOptions): Promise<Response> {
  const req = new Request(input, init);
  if (init?.proxy) warnOnce("http fetch proxy", "proxies are not supported");
  let body: string | undefined;
  if (req.body) {
    const bytes = new Uint8Array(await req.arrayBuffer());
    body = new TextDecoder("utf-8", { fatal: false }).decode(bytes);
    if (new TextEncoder().encode(body).byteLength !== bytes.byteLength)
      warnOnce("http fetch binary body", "request bodies are sent as text; binary bytes may change");
  }
  const headers: Record<string, string> = {};
  req.headers.forEach((v, k) => (headers[k] = v));
  const res = await http.fetch(
    {
      url: req.url,
      method: req.method.toUpperCase() as Method,
      headers,
      ...(body !== undefined ? { body } : {}),
      responseType: "base64",
      ...(init?.connectTimeout ? { timeoutMs: init.connectTimeout } : {}),
      ...(init?.maxRedirections !== undefined ? { maxRedirects: init.maxRedirections } : {}),
    },
    init?.signal ? { signal: init.signal } : undefined,
  );
  const outHeaders = new Headers();
  const raw = res.headers as Record<string, string | string[]> | Array<[string, string]> | null;
  if (Array.isArray(raw)) for (const [k, v] of raw) outHeaders.append(k, v);
  else if (raw) for (const [k, v] of Object.entries(raw)) for (const x of Array.isArray(v) ? v : [v]) outHeaders.append(k, x);
  const nobody = res.status === 204 || res.status === 304 || req.method === "HEAD";
  const response = new Response(nobody ? null : (fromBase64(res.body) as BlobPart), { status: res.status, headers: outHeaders });
  Object.defineProperty(response, "url", { value: res.url });
  return response;
}

