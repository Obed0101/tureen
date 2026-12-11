// @module @tauri-apps/plugin-autostart
// @map enable not-implemented - Starting at login is not implemented.
// @map disable not-implemented - Starting at login is not implemented.
// @map isEnabled not-implemented - Resolves to false: starting at login is not implemented.
import { notImplemented } from "./internal.js";

export const enable = () => notImplemented("autostart enable", "starting at login is not implemented");
export const disable = () => notImplemented("autostart disable", "starting at login is not implemented");
export async function isEnabled(): Promise<boolean> {
  return false;
}
