// @module @tauri-apps/api/core
// @map invoke mapped - Same call: dispatches app commands to tureen-shim/commands.ts (TypeScript ports) or to native operations named by --stubs; plugin:* commands reject.
// @map Channel partial - Local object with onmessage; a native operation cannot write to it, use events.
// @map isTauri mapped - Returns true inside a Tureen window.
// @map convertFileSrc not-implemented - No asset protocol for local files: use loadFileSrc(path) from this module (fs.readFile into a blob: URL).
// @map transformCallback not-implemented - Internal Tauri IPC helper with no equivalent.
// @map addPluginListener not-implemented - Mobile plugin events are not implemented.
// @map Resource partial - Local class; close() only forgets the id.
// @map PluginListener partial - Local class; unregister() does nothing.
// @map checkPermissions not-implemented - Mobile plugin permissions are not implemented.
// @map requestPermissions not-implemented - Mobile plugin permissions are not implemented.
// @map SERIALIZE_TO_IPC_FN mapped - Objects with this method are serialized through it.
import { fs, invoke as tureenInvoke } from "@tureen/api";
import { commands, native } from "./commands.js";
import { notImplemented, unsupported } from "./internal.js";

export type InvokeArgs = Record<string, unknown> | number[] | ArrayBuffer | Uint8Array;
export interface InvokeOptions {
  headers?: HeadersInit | Record<string, string>;
}
export type PermissionState = "granted" | "denied" | "prompt" | "prompt-with-rationale";
export const SERIALIZE_TO_IPC_FN = "__TAURI_TO_IPC_KEY__";

function serialize(value: unknown): unknown {
  if (value && typeof value === "object") {
    const fn = (value as Record<string, unknown>)[SERIALIZE_TO_IPC_FN];
    if (typeof fn === "function") return fn.call(value);
    if (Array.isArray(value)) return value.map(serialize);
    if (Object.getPrototypeOf(value) === Object.prototype) {
      const out: Record<string, unknown> = {};
      for (const [k, v] of Object.entries(value)) out[k] = serialize(v);
      return out;
    }
  }
  return value;
}

/** Calls an app command ported to TypeScript or to a native operation. */
export async function invoke<T>(cmd: string, args: InvokeArgs = {}, _options?: InvokeOptions): Promise<T> {
  if (cmd.startsWith("plugin:"))
    throw unsupported(`invoke("${cmd}")`, "direct plugin commands are not available; call the matching @tureen/api module");
  const params = (serialize(args) ?? {}) as Record<string, unknown>;
  const ported = Object.prototype.hasOwnProperty.call(commands, cmd) ? commands[cmd] : undefined;
  if (ported) return (await ported(params)) as T;
  const op = Object.prototype.hasOwnProperty.call(native, cmd) ? native[cmd] : undefined;
  if (op) return tureenInvoke<T>(op, params);
  throw unsupported(`invoke("${cmd}")`, "command not ported: add it to tureen-shim/commands.ts", "commands");
}

export function isTauri(): boolean {
  return typeof (globalThis as { __tureen?: unknown }).__tureen === "object";
}

export class Channel<T = unknown> {
  readonly id = Math.floor(Math.random() * 2 ** 31);
  onmessage: (response: T) => void = () => {};
  constructor(onmessage?: (response: T) => void) {
    if (onmessage) this.onmessage = onmessage;
  }
  /** Delivers a message locally, e.g. from a ported command. */
  send(message: T): void {
    this.onmessage(message);
  }
  toJSON(): string {
    return `__CHANNEL__:${this.id}`;
  }
}

export class PluginListener {
  constructor(public plugin: string, public event: string, public channelId: number) {}
  async unregister(): Promise<void> {}
}

export class Resource {
  #rid: number;
  constructor(rid: number) {
    this.#rid = rid;
  }
  get rid(): number {
    return this.#rid;
  }
  async close(): Promise<void> {}
}

export function convertFileSrc(filePath: string, _protocol = "asset"): string {
  throw unsupported("convertFileSrc", `no asset protocol; use await loadFileSrc(${JSON.stringify(filePath)})`);
}

/** Tureen replacement for convertFileSrc: reads the file and returns a blob: URL. */
export async function loadFileSrc(filePath: string, type = ""): Promise<string> {
  const bytes = await fs.readFile({ path: filePath });
  return URL.createObjectURL(new Blob([bytes as BlobPart], type ? { type } : {}));
}

export function transformCallback(): number {
  throw unsupported("transformCallback", "internal Tauri IPC helper");
}

export function addPluginListener(): Promise<PluginListener> {
  return notImplemented("addPluginListener", "mobile plugin events are not implemented");
}

export function checkPermissions(): Promise<never> {
  return notImplemented("checkPermissions");
}

export function requestPermissions(): Promise<never> {
  return notImplemented("requestPermissions");
}
