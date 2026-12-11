// @module @tauri-apps/api/window
// @map getCurrentWindow partial window:read Label from the page URL, confirmed by window.getInfo; see the Window rows.
// @map getAllWindows partial window:read window.list.
// @map Window partial window:read close, destroy, setTitle, setSize, setFocus, show (focus; opens a hidden window of tauri.conf.json with window.create), hide (closes such a window), title, innerSize, scale factor, theme, focus, resize and drag-drop events work; other controls are logged no-ops.
// @map currentMonitor partial - Built from window.screen; one monitor only.
// @map primaryMonitor partial - Built from window.screen; one monitor only.
// @map availableMonitors partial - Built from window.screen; one monitor only.
// @map monitorFromPoint partial - Built from window.screen; one monitor only.
// @map cursorPosition not-implemented - No cursor position outside page events.
// @map LogicalSize mapped - Same class.
// @map PhysicalSize mapped - Same class.
// @map LogicalPosition mapped - Same class.
// @map PhysicalPosition mapped - Same class.
// @map UserAttentionType mapped - Enum; requestUserAttention is a no-op.
// @map Effect mapped - Enum; effects are not implemented.
// @map EffectState mapped - Enum; effects are not implemented.
// @map ProgressBarStatus mapped - Enum; progress bars are not implemented.
// @map CloseRequestedEvent partial - Type; close requests are not reported to the page.
// @map Theme mapped - Type.
// @map Monitor mapped - Type.
// @map WindowOptions partial - Type; only url, title, width and height apply.
import { dragdrop, window as win } from "@tureen/api";
import { LogicalPosition, LogicalSize, PhysicalPosition, PhysicalSize, Size, logical } from "./dpi.js";
import { emit as eventEmit, emitTo as eventEmitTo, listen as eventListen, once as eventOnce } from "./event.js";
import type { EventCallback, EventName, EventTarget, UnlistenFn } from "./event.js";
import { windows as configured } from "./config.js";
import { currentLabel, labelReady, noop, warnOnce } from "./internal.js";

export { LogicalPosition, LogicalSize, PhysicalPosition, PhysicalSize };
export type Theme = "light" | "dark";
export enum UserAttentionType {
  Critical = 1,
  Informational = 2,
}
export enum ProgressBarStatus {
  None = "none",
  Normal = "normal",
  Indeterminate = "indeterminate",
  Paused = "paused",
  Error = "error",
}
export enum EffectState {
  FollowsWindowActiveState = "followsWindowActiveState",
  Active = "active",
  Inactive = "inactive",
}
export enum Effect {
  Mica = "mica",
  Blur = "blur",
  Acrylic = "acrylic",
  Tabbed = "tabbed",
}
export interface Monitor {
  name: string | null;
  size: PhysicalSize;
  position: PhysicalPosition;
  workArea: { position: PhysicalPosition; size: PhysicalSize };
  scaleFactor: number;
}
export interface CloseRequestedEvent {
  event: EventName;
  id: number;
  preventDefault(): void;
  isPreventDefault(): boolean;
}
export interface WindowOptions {
  url?: string;
  title?: string;
  width?: number;
  height?: number;
  [option: string]: unknown;
}

const ratio = () => (typeof devicePixelRatio === "number" ? devicePixelRatio : 1);

/** Controls Tureen does not implement: logged no-ops that resolve. */
const NOOPS = [
  "center", "requestUserAttention", "setResizable", "setMaximizable", "setMinimizable", "setClosable",
  "maximize", "unmaximize", "toggleMaximize", "minimize", "setDecorations", "setShadow",
  "setEffects", "clearEffects", "setAlwaysOnTop", "setAlwaysOnBottom", "setContentProtected", "setMinSize",
  "setMaxSize", "setSizeConstraints", "setPosition", "setIcon", "setSkipTaskbar", "setCursorGrab",
  "setCursorVisible", "setCursorIcon", "setCursorPosition", "setIgnoreCursorEvents", "startDragging",
  "startResizeDragging", "setBadgeCount", "setBadgeLabel", "setOverlayIcon", "setProgressBar",
  "setVisibleOnAllWorkspaces", "setTitleBarStyle", "setTheme", "setBackgroundColor", "setEnabled",
  "setFocusable", "setSimpleFullscreen",
] as const;
type Noop = (...args: unknown[]) => Promise<void>;

export interface Window extends Record<(typeof NOOPS)[number], Noop> {}

/** A window of tauri.conf.json with "visible": false: opened by show(), closed by hide(). */
function hidden(label: string) {
  return configured.find((w) => w.label === label && w.hidden);
}

async function isOpen(label: string): Promise<boolean> {
  return (await win.list()).some((w) => w.label === label);
}

export class Window {
  label: string;
  listeners: Record<string, unknown[]> = {};

  constructor(label: string, options: WindowOptions = {}) {
    this.label = label;
    if (options.url === undefined && options.title === undefined && options.width === undefined) return;
    win
      .create({ label, url: options.url, title: options.title, width: options.width, height: options.height })
      .then(() => eventEmit(`tauri://created`))
      .catch((e: unknown) => warnOnce(`new Window(${label})`, String(e)));
  }

  static getCurrent(): Window {
    return getCurrentWindow();
  }
  static async getAll(): Promise<Window[]> {
    return getAllWindows();
  }
  static async getByLabel(label: string): Promise<Window | null> {
    return hidden(label) || (await isOpen(label)) ? new Window(label) : null;
  }
  static async getFocusedWindow(): Promise<Window | null> {
    return typeof document !== "undefined" && document.hasFocus() ? getCurrentWindow() : null;
  }

  private get here(): boolean {
    return this.label === currentLabel;
  }

  listen<T>(event: EventName, handler: EventCallback<T>): Promise<UnlistenFn> {
    return eventListen(event, handler);
  }
  once<T>(event: EventName, handler: EventCallback<T>): Promise<UnlistenFn> {
    return eventOnce(event, handler);
  }
  emit(event: string, payload?: unknown): Promise<void> {
    return eventEmit(event, payload);
  }
  emitTo(target: string | EventTarget, event: string, payload?: unknown): Promise<void> {
    return eventEmitTo(target, event, payload);
  }

  async scaleFactor(): Promise<number> {
    return ratio();
  }
  async innerSize(): Promise<PhysicalSize> {
    const i = await win.getInfo({ label: this.label });
    return new PhysicalSize(i.width * ratio(), i.height * ratio());
  }
  async outerSize(): Promise<PhysicalSize> {
    if (this.here && typeof outerWidth === "number") return new PhysicalSize(outerWidth * ratio(), outerHeight * ratio());
    return this.innerSize();
  }
  async innerPosition(): Promise<PhysicalPosition> {
    return this.outerPosition();
  }
  async outerPosition(): Promise<PhysicalPosition> {
    warnOnce("Window.outerPosition", "approximated from window.screenX and screenY");
    return this.here && typeof screenX === "number"
      ? new PhysicalPosition(screenX * ratio(), screenY * ratio())
      : new PhysicalPosition(0, 0);
  }
  async title(): Promise<string> {
    return (await win.getInfo({ label: this.label })).title;
  }
  async theme(): Promise<Theme | null> {
    if (typeof matchMedia !== "function") return null;
    return matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light";
  }
  async isFullscreen(): Promise<boolean> {
    return this.here && typeof document !== "undefined" && !!document.fullscreenElement;
  }
  async isFocused(): Promise<boolean> {
    return this.here && typeof document !== "undefined" && document.hasFocus();
  }
  async isVisible(): Promise<boolean> {
    return hidden(this.label) ? isOpen(this.label) : true;
  }
  async isMinimized(): Promise<boolean> {
    return this.here && typeof document !== "undefined" && document.visibilityState === "hidden";
  }
  async isMaximized(): Promise<boolean> {
    return false;
  }
  async isDecorated(): Promise<boolean> {
    return true;
  }
  async isResizable(): Promise<boolean> {
    return true;
  }
  async isMaximizable(): Promise<boolean> {
    return true;
  }
  async isMinimizable(): Promise<boolean> {
    return true;
  }
  async isClosable(): Promise<boolean> {
    return true;
  }
  async isEnabled(): Promise<boolean> {
    return true;
  }
  async isAlwaysOnTop(): Promise<boolean> {
    return false;
  }

  async setTitle(title: string): Promise<void> {
    await win.setTitle({ label: this.label, title });
  }
  async setSize(size: LogicalSize | PhysicalSize | Size): Promise<void> {
    const s = logical(size);
    await win.setSize({ label: this.label, width: Math.round(s.width), height: Math.round(s.height) });
  }
  async setFocus(): Promise<void> {
    await win.focus({ label: this.label });
  }
  async show(): Promise<void> {
    const h = hidden(this.label);
    if (h && !(await isOpen(this.label))) {
      await win.create({ label: h.label, url: h.url, title: h.title, width: h.width, height: h.height });
      return;
    }
    if (!h) warnOnce("Window.show", "Tureen has no show or hide operation; focusing instead");
    await win.focus({ label: this.label }).catch(() => undefined);
  }
  async hide(): Promise<void> {
    if (hidden(this.label)) {
      if (await isOpen(this.label)) await win.close({ label: this.label });
      return;
    }
    warnOnce("Window.hide", "not implemented in Tureen for windows that open at start; ignored");
  }
  async unminimize(): Promise<void> {
    await this.show();
  }
  async close(): Promise<void> {
    await win.close({ label: this.label });
  }
  async destroy(): Promise<void> {
    await this.close();
  }
  async setFullscreen(fullscreen: boolean): Promise<void> {
    if (!this.here || typeof document === "undefined") return warnOnce("Window.setFullscreen", "only the current window");
    if (fullscreen && !document.fullscreenElement) await document.documentElement.requestFullscreen();
    if (!fullscreen && document.fullscreenElement) await document.exitFullscreen();
  }

  async onResized(handler: EventCallback<PhysicalSize>): Promise<UnlistenFn> {
    if (!this.here || typeof addEventListener !== "function") return () => {};
    const fn = () =>
      handler({ event: "tauri://resize", id: 0, payload: new PhysicalSize(innerWidth * ratio(), innerHeight * ratio()) });
    addEventListener("resize", fn);
    return () => removeEventListener("resize", fn);
  }
  async onMoved(_handler: EventCallback<PhysicalPosition>): Promise<UnlistenFn> {
    warnOnce("Window.onMoved", "move events are not implemented; the listener never fires");
    return () => {};
  }
  async onCloseRequested(_handler: (event: CloseRequestedEvent) => void | Promise<void>): Promise<UnlistenFn> {
    warnOnce("Window.onCloseRequested", "close requests are not reported to the page; use rt.on_window_closed in a custom host");
    return () => {};
  }
  async onFocusChanged(handler: EventCallback<boolean>): Promise<UnlistenFn> {
    if (!this.here || typeof addEventListener !== "function") return () => {};
    const focus = () => handler({ event: "tauri://focus", id: 0, payload: true });
    const blur = () => handler({ event: "tauri://blur", id: 0, payload: false });
    addEventListener("focus", focus);
    addEventListener("blur", blur);
    return () => {
      removeEventListener("focus", focus);
      removeEventListener("blur", blur);
    };
  }
  async onScaleChanged(_handler: EventCallback<{ scaleFactor: number; size: PhysicalSize }>): Promise<UnlistenFn> {
    warnOnce("Window.onScaleChanged", "scale changes are not reported; the listener never fires");
    return () => {};
  }
  async onThemeChanged(handler: EventCallback<Theme>): Promise<UnlistenFn> {
    if (typeof matchMedia !== "function") return () => {};
    const q = matchMedia("(prefers-color-scheme: dark)");
    const fn = () => handler({ event: "tauri://theme-changed", id: 0, payload: q.matches ? "dark" : "light" });
    q.addEventListener("change", fn);
    return () => q.removeEventListener("change", fn);
  }
  async onDragDropEvent(
    handler: EventCallback<{ type: "drop"; paths: string[]; position: PhysicalPosition }>,
  ): Promise<UnlistenFn> {
    await dragdrop.enable().catch(() => warnOnce("dragdrop", "dragdrop:receive is not granted"));
    return dragdrop.onDrop((p) =>
      handler({ event: "tauri://drag-drop", id: 0, payload: { type: "drop", paths: p.paths, position: new PhysicalPosition(0, 0) } }),
    );
  }
}

for (const name of NOOPS) {
  if (!(name in Window.prototype))
    Object.defineProperty(Window.prototype, name, { value: noop(`Window.${name}`), writable: true, configurable: true });
}

export function getCurrentWindow(): Window {
  return new Window(currentLabel);
}

export async function getAllWindows(): Promise<Window[]> {
  await labelReady;
  return (await win.list()).map((w) => new Window(w.label));
}

function screenMonitor(): Monitor {
  const r = ratio();
  const s = typeof screen === "undefined" ? { width: 0, height: 0, availWidth: 0, availHeight: 0 } : screen;
  return {
    name: null,
    size: new PhysicalSize(s.width * r, s.height * r),
    position: new PhysicalPosition(0, 0),
    workArea: { position: new PhysicalPosition(0, 0), size: new PhysicalSize(s.availWidth * r, s.availHeight * r) },
    scaleFactor: r,
  };
}

export async function currentMonitor(): Promise<Monitor | null> {
  return screenMonitor();
}
export async function primaryMonitor(): Promise<Monitor | null> {
  return screenMonitor();
}
export async function monitorFromPoint(_x: number, _y: number): Promise<Monitor | null> {
  return screenMonitor();
}
export async function availableMonitors(): Promise<Monitor[]> {
  return [screenMonitor()];
}
export async function cursorPosition(): Promise<PhysicalPosition> {
  warnOnce("cursorPosition", "not implemented in Tureen");
  return new PhysicalPosition(0, 0);
}
