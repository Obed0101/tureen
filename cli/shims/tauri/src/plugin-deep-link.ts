// @module @tauri-apps/plugin-deep-link
// @map getCurrent mapped deeplink:read deeplink.getCurrent; null when empty.
// @map onOpenUrl mapped - The deeplink.open event, one URL per call.
// @map register not-implemented - Schemes come from modules.deeplink.schemes; run-time registration is not implemented.
// @map unregister not-implemented - Run-time registration is not implemented.
// @map isRegistered not-implemented - Run-time registration is not implemented.
import { deeplink } from "@tureen/api";
import { notImplemented } from "./internal.js";

export async function getCurrent(): Promise<string[] | null> {
  const urls = await deeplink.getCurrent();
  return urls.length ? urls : null;
}

export async function onOpenUrl(handler: (urls: string[]) => void): Promise<() => void> {
  return deeplink.onOpen((e) => handler([e.url]));
}

export const register = (_scheme: string) => notImplemented("deep-link register", "declare schemes in modules.deeplink.schemes");
export const unregister = (_scheme: string) => notImplemented("deep-link unregister");
export const isRegistered = (_scheme: string) => notImplemented("deep-link isRegistered");
