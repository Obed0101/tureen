// @module @tauri-apps/api/webviewWindow
// @map WebviewWindow partial window:read A Window: one WebView per window; webview-only controls are logged no-ops.
// @map getCurrentWebviewWindow partial window:read Same as getCurrentWindow.
// @map getAllWebviewWindows partial window:read window.list.
// @map WebviewOptions partial - Type; only url, title, width, height and visible apply.
// @map WindowOptions partial - Type; only url, title, width, height and visible apply.
import { window as win } from "@tureen/api";
import { currentLabel, labelReady, noop } from "./internal.js";
import { Window, type WindowOptions } from "./window.js";

export type { WindowOptions };
export type WebviewOptions = WindowOptions;

const WEBVIEW_NOOPS = ["setZoom", "setAutoResize", "reparent", "clearAllBrowsingData", "setBackgroundColor", "print"] as const;
type Noop = (...args: unknown[]) => Promise<void>;
export interface WebviewWindow extends Record<(typeof WEBVIEW_NOOPS)[number], Noop> {}

export class WebviewWindow extends Window {
  constructor(label: string, options: WindowOptions = {}) {
    super(label, options);
  }
  static override getCurrent(): WebviewWindow {
    return getCurrentWebviewWindow();
  }
  static override async getAll(): Promise<WebviewWindow[]> {
    return getAllWebviewWindows();
  }
  static override async getByLabel(label: string): Promise<WebviewWindow | null> {
    return (await Window.getByLabel(label)) ? new WebviewWindow(label) : null;
  }
  get window(): Window {
    return this;
  }
}

for (const name of WEBVIEW_NOOPS)
  Object.defineProperty(WebviewWindow.prototype, name, { value: noop(`WebviewWindow.${name}`), writable: true, configurable: true });

export function getCurrentWebviewWindow(): WebviewWindow {
  return new WebviewWindow(currentLabel);
}

export async function getAllWebviewWindows(): Promise<WebviewWindow[]> {
  await labelReady;
  return (await win.list()).map((w) => new WebviewWindow(w.label));
}
