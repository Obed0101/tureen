// @module @tauri-apps/plugin-opener
// @map openUrl mapped shell:open Same call; the URL must match capabilities[].scopes.shell.
// @map openPath not-implemented - Opening files with the default application is not implemented.
// @map revealItemInDir not-implemented - Revealing files in the file manager is not implemented.
import { shell } from "@tureen/api";
import { notImplemented } from "./internal.js";

export async function openUrl(url: string | URL, _openWith?: string): Promise<void> {
  if (_openWith) console.warn("[tureen-shim] openUrl: openWith is ignored");
  await shell.open({ url: String(url) });
}

export function openPath(_path: string, _openWith?: string): Promise<void> {
  return notImplemented("openPath", "opening files with the default application is not implemented");
}

export function revealItemInDir(_path: string | string[]): Promise<void> {
  return notImplemented("revealItemInDir", "revealing files is not implemented");
}
