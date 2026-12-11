// Replaced by `tureen migrate`: one entry per #[tauri::command] of the app.
// Port each body to TypeScript over @tureen/api, or name a native operation
// in `native` (written by `tureen migrate --stubs`).
import type { Handler } from "./internal.js";

export const commands: Record<string, Handler> = {};
export const native: Record<string, string> = {};
