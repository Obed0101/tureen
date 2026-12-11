// @module @tauri-apps/api/app
// @map getName mapped app:read app.getInfo().name.
// @map getVersion mapped app:read app.getInfo().version.
// @map getIdentifier mapped app:read app.getInfo().id.
// @map getTauriVersion partial app:read Returns the Tureen runtime version.
// @map getBundleType not-implemented - No bundle type at run time.
// @map show not-implemented - macOS application visibility is not implemented.
// @map hide not-implemented - macOS application visibility is not implemented.
// @map setTheme not-implemented - The page follows the system theme.
// @map defaultWindowIcon not-implemented - No image module.
// @map setDockVisibility not-implemented - Dock control is not implemented.
import { app } from "@tureen/api";
import { noop, notImplemented } from "./internal.js";

export async function getName(): Promise<string> {
  return (await app.getInfo()).name;
}
export async function getVersion(): Promise<string> {
  return (await app.getInfo()).version;
}
export async function getIdentifier(): Promise<string> {
  return (await app.getInfo()).id;
}
export async function getTauriVersion(): Promise<string> {
  return (await app.getInfo()).runtimeVersion;
}
export const getBundleType = () => notImplemented("getBundleType");
export const show = noop("app.show");
export const hide = noop("app.hide");
export const setTheme = noop("app.setTheme");
export const setDockVisibility = noop("app.setDockVisibility");
export const defaultWindowIcon = () => notImplemented("defaultWindowIcon", "no image module");
