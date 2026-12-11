// @module @tauri-apps/plugin-process
// @map exit mapped app:exit app.exit.
// @map relaunch not-implemented - Restarting the app is not implemented.
import { app } from "@tureen/api";
import { notImplemented } from "./internal.js";

export async function exit(code = 0): Promise<void> {
  await app.exit({ code });
}

export function relaunch(): Promise<void> {
  return notImplemented("relaunch", "restarting the app is not implemented; ask the user to reopen it");
}
