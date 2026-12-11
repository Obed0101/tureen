// Shared helpers of the Tauri compatibility shims that `tureen migrate`
// writes to tureen-shim/. Not a Tauri module: nothing maps to it.
import { TureenError, window as win } from "@tureen/api";
import { windows } from "./config.js";

const warned = new Set<string>();

/** Logs once per API that a Tauri call has no Tureen equivalent. */
export function warnOnce(api: string, detail: string): void {
  if (warned.has(api)) return;
  warned.add(api);
  console.warn(`[tureen-shim] ${api}: ${detail}`);
}

/** Rejects with E_UNSUPPORTED and the documentation hint for `api`. */
export function notImplemented(api: string, detail = "not implemented in Tureen"): Promise<never> {
  return Promise.reject(unsupported(api, detail));
}

export function unsupported(api: string, detail = "not implemented in Tureen", section = "not-implemented"): Error {
  const message = `${api}: ${detail} (see docs/guides/migrating.md#${section})`;
  try {
    return new TureenError("E_UNSUPPORTED", message);
  } catch {
    return new Error(message);
  }
}

/** A no-op for a window control Tureen does not implement; logs once. */
export function noop(api: string): () => Promise<void> {
  return async () => warnOnce(api, "not implemented in Tureen; ignored");
}

/** Tauri event names allow "/"; Tureen names allow [A-Za-z0-9_.:-]. */
export function eventName(name: string): string {
  return name.replace(/\//g, ".");
}

function guessLabel(): string {
  const path = typeof location === "undefined" ? "/" : location.pathname;
  const query = typeof location === "undefined" ? "" : location.search;
  const strip = (p: string) => p.replace(/\/index\.html$/, "/").replace(/\/+$/, "") || "/";
  const split = (url: string) => {
    const q = url.search(/[?#]/);
    return q < 0 ? [url, ""] : [url.slice(0, q), url[q] === "?" ? url.slice(q).replace(/#.*$/, "") : ""];
  };
  const here = strip(path);
  // Windows that differ only by query ("/?view=settings") match on both.
  for (const w of windows) {
    const [p, q] = split(w.url ?? "/");
    if (strip(p) === here && q === query) return w.label;
  }
  for (const w of windows) if (strip(split(w.url ?? "/")[0]) === here) return w.label;
  return windows[0]?.label ?? "main";
}

/** The label of this window: guessed from the URL, then confirmed by window.getInfo. */
export let currentLabel = guessLabel();
export const labelReady: Promise<string> = (async () => {
  try {
    currentLabel = (await win.getInfo()).label;
  } catch {
    // window:read not granted or not in a Tureen window: keep the guess.
  }
  return currentLabel;
})();

/** Runs an SDK call at module load without throwing outside a Tureen window (SSR, prerender, tests). */
export function quietly<T>(call: () => Promise<T>): Promise<T | undefined> {
  try {
    return call().catch(() => undefined);
  } catch {
    return Promise.resolve(undefined);
  }
}

/** Base64 of bytes, for http bodies. */
export function toBase64(bytes: Uint8Array): string {
  let s = "";
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(s);
}

export function fromBase64(text: string): Uint8Array {
  const s = atob(text);
  const out = new Uint8Array(s.length);
  for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
  return out;
}

export type Handler = (args: Record<string, unknown>) => unknown;
