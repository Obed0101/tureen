// @module @tauri-apps/plugin-websocket
// @map default partial - The WebView WebSocket: add the URL to security.csp connect-src; custom headers are not supported.
// @map Message mapped - Type.
// @map ConnectionConfig partial - Type; headers and limits are ignored.
import { unsupported, warnOnce } from "./internal.js";

export type Message =
  | { type: "Text"; data: string }
  | { type: "Binary"; data: number[] }
  | { type: "Ping"; data: number[] }
  | { type: "Pong"; data: number[] }
  | { type: "Close"; data: { code: number; reason: string } | null };
export interface ConnectionConfig {
  headers?: HeadersInit;
  [option: string]: unknown;
}

export default class WebSocket {
  private listeners = new Set<(m: Message) => void>();
  private constructor(private ws: globalThis.WebSocket) {
    ws.binaryType = "arraybuffer";
    ws.onmessage = (e) => {
      const m: Message = typeof e.data === "string"
        ? { type: "Text", data: e.data }
        : { type: "Binary", data: Array.from(new Uint8Array(e.data as ArrayBuffer)) };
      for (const l of this.listeners) l(m);
    };
    ws.onclose = (e) => {
      for (const l of this.listeners) l({ type: "Close", data: { code: e.code, reason: e.reason } });
    };
  }
  get id(): number {
    return 0;
  }
  static connect(url: string, config?: ConnectionConfig): Promise<WebSocket> {
    if (config?.headers) warnOnce("WebSocket headers", "custom headers are not supported by the WebView WebSocket");
    return new Promise((resolve, reject) => {
      const ws = new globalThis.WebSocket(url);
      ws.onopen = () => resolve(new WebSocket(ws));
      ws.onerror = () => reject(unsupported(`WebSocket.connect(${url})`, "connection failed; is the URL in security.csp connect-src?"));
    });
  }
  addListener(cb: (m: Message) => void): () => void {
    this.listeners.add(cb);
    return () => this.listeners.delete(cb);
  }
  async send(message: Message | string | number[]): Promise<void> {
    if (typeof message === "string") this.ws.send(message);
    else if (Array.isArray(message)) this.ws.send(new Uint8Array(message));
    else if (message.type === "Text") this.ws.send(message.data);
    else if (message.type === "Binary") this.ws.send(new Uint8Array(message.data));
    else if (message.type === "Close") this.ws.close(message.data?.code ?? 1000, message.data?.reason);
  }
  async disconnect(): Promise<void> {
    this.ws.close();
  }
}
