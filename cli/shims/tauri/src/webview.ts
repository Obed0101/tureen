// @module @tauri-apps/api/webview
// @map Webview partial window:read The WebView of a window; webview-only controls are logged no-ops.
// @map getCurrentWebview partial window:read The WebView of the current window.
// @map getAllWebviews partial window:read One WebView per window.
// @map WebviewOptions partial - Type; only url, title, width and height apply.
// @map DragDropEvent partial - Type; only drop events with paths.
import { WebviewWindow, getAllWebviewWindows, getCurrentWebviewWindow } from "./webviewWindow.js";
import type { PhysicalPosition } from "./dpi.js";

export type WebviewOptions = { url?: string; title?: string; width?: number; height?: number };
export type DragDropEvent =
  | { type: "enter"; paths: string[]; position: PhysicalPosition }
  | { type: "over"; position: PhysicalPosition }
  | { type: "drop"; paths: string[]; position: PhysicalPosition }
  | { type: "leave" };

export { WebviewWindow as Webview };

export function getCurrentWebview(): WebviewWindow {
  return getCurrentWebviewWindow();
}

export function getAllWebviews(): Promise<WebviewWindow[]> {
  return getAllWebviewWindows();
}
