// @module @tauri-apps/api/window
// @map getCurrentWindow partial window:read Label from the page URL, confirmed by window.getInfo; see the Window rows.
// @map getAllWindows partial window:read window.list.
// @map Window partial window:read close, destroy, onCloseRequested, setTitle, setSize, setTheme, maximize/unmaximize/toggleMaximize/isMaximized, setFocus, show, hide, isVisible, isFullscreen, title, innerSize, scale factor, theme, focus, resize, the four drag-drop phases and startDragging work; other controls are logged no-ops.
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
// @map CloseRequestedEvent mapped - Type; onCloseRequested enables the runtime close guard.
// @map Theme mapped - Type.
// @map Monitor mapped - Type.
// @map WindowOptions partial - Type; url, title, width, height, visible, minWidth, minHeight, center, backgroundColor, titleBarStyle, hiddenTitle, theme, state, preventOverflow and trafficLightPosition apply.
import { dragdrop, listen as tureenListen, window as win } from "@tureen/api";
import { LogicalPosition, LogicalSize, PhysicalPosition, PhysicalSize, Size, logical } from "./dpi.js";
import { emit as eventEmit, emitTo as eventEmitTo, listen as eventListen, once as eventOnce } from "./event.js";
import type { EventCallback, EventName, EventTarget, UnlistenFn } from "./event.js";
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
  minWidth?: number;
  minHeight?: number;
  visible?: boolean;
  center?: boolean;
  backgroundColor?: string;
  titleBarStyle?: "visible" | "hidden" | "overlay";
  hiddenTitle?: boolean;
  theme?: "light" | "dark" | "system";
  state?: boolean;
  preventOverflow?: boolean;
  /** Tureen macOS extension; Tauri ignores it outside macOS. */
  trafficLightPosition?: { x: number; y: number };
  [option: string]: unknown;
}
export interface DragDropEvent {
  type: "enter" | "over" | "drop" | "leave";
  paths: string[];
  position: PhysicalPosition;
}

// A Window constructor without any of these creates nothing; the runtime
// window already exists (getCurrentWindow) or is opened by another call.
const CREATE_OPTIONS = [
  "url", "title", "width", "height", "minWidth", "minHeight", "visible", "center", "backgroundColor",
  "titleBarStyle", "hiddenTitle", "theme", "state", "preventOverflow", "trafficLightPosition",
] as const;

const ratio = () => (typeof devicePixelRatio === "number" ? devicePixelRatio : 1);

/** Controls Tureen does not implement: logged no-ops that resolve. */
const NOOPS = [
  "center", "requestUserAttention", "setResizable", "setMaximizable", "setMinimizable", "setClosable",
  "minimize", "setDecorations", "setShadow",
  "setEffects", "clearEffects", "setAlwaysOnTop", "setAlwaysOnBottom", "setContentProtected", "setMinSize",
  "setMaxSize", "setSizeConstraints", "setPosition", "setIcon", "setSkipTaskbar", "setCursorGrab",
  "setCursorVisible", "setCursorIcon", "setCursorPosition", "setIgnoreCursorEvents",
  "startResizeDragging", "setBadgeCount", "setBadgeLabel", "setOverlayIcon", "setProgressBar",
  "setVisibleOnAllWorkspaces", "setTitleBarStyle", "setBackgroundColor", "setEnabled",
  "setFocusable", "setSimpleFullscreen",
] as const;
type Noop = (...args: unknown[]) => Promise<void>;

export interface Window extends Record<(typeof NOOPS)[number], Noop> {}

async function isOpen(label: string): Promise<boolean> {
  return (await win.list()).some((w) => w.label === label);
}

// The close guard is runtime state, so reference-count the page listeners:
// the first onCloseRequested enables it, the last unlisten disables it.
type CloseHandler = (event: CloseRequestedEvent) => void | Promise<void>;

const closeGuards = new Map<string, number>();
const closeHandlers = new Map<string, CloseHandler[]>();
const closeListeners = new Map<string, () => void>();

async function acquireCloseGuard(label: string): Promise<void> {
  const count = closeGuards.get(label) ?? 0;
  if (count === 0) await win.setCloseGuard({ label, enabled: true });
  closeGuards.set(label, count + 1);
}

async function releaseCloseGuard(label: string): Promise<void> {
  const count = closeGuards.get(label) ?? 1;
  if (count > 1) {
    closeGuards.set(label, count - 1);
    return;
  }
  closeGuards.delete(label);
  await win.setCloseGuard({ label, enabled: false });
}

function ensureCloseListener(label: string): void {
  if (closeListeners.has(label)) return;
  closeListeners.set(
    label,
    tureenListen("window.close-requested", () => {
      void dispatchCloseRequest(label);
    }),
  );
}

// Tauri dispatches one close request to every listener; any preventDefault()
// wins. A handler that throws leaves the window open. Without a prevent, the
// shim force-closes once.
async function dispatchCloseRequest(label: string): Promise<void> {
  const handlers = closeHandlers.get(label);
  if (!handlers || handlers.length === 0) return;
  let prevented = false;
  const event: CloseRequestedEvent = {
    event: "tauri://close-requested",
    id: 0,
    preventDefault: () => {
      prevented = true;
    },
    isPreventDefault: () => prevented,
  };
  let failed = false;
  for (const handler of [...handlers]) {
    try {
      await handler(event);
    } catch (e) {
      failed = true;
      warnOnce("Window.onCloseRequested", `handler failed: ${String(e)}`);
    }
  }
  if (prevented || failed) return;
  try {
    await win.close({ label, force: true });
  } catch (e) {
    // A handler that already force-closed the window is fine.
    if ((e as { code?: unknown } | null)?.code !== "E_NOT_FOUND") {
      warnOnce("Window.onCloseRequested", `force close failed: ${String(e)}`);
    }
  }
}

export class Window {
  label: string;
  listeners: Record<string, unknown[]> = {};

  constructor(label: string, options: WindowOptions = {}) {
    this.label = label;
    if (!CREATE_OPTIONS.some((key) => options[key] !== undefined)) return;
    win
      .create({
        label, url: options.url, title: options.title, width: options.width, height: options.height,
        visible: options.visible === false ? false : undefined,
        minWidth: options.minWidth, minHeight: options.minHeight, center: options.center,
        backgroundColor: options.backgroundColor, titleBarStyle: options.titleBarStyle,
        hiddenTitle: options.hiddenTitle, theme: options.theme, state: options.state,
        preventOverflow: options.preventOverflow, trafficLightPosition: options.trafficLightPosition,
      })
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
    return (await isOpen(label)) ? new Window(label) : null;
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
    return (await win.getInfo({ label: this.label })).fullscreen;
  }
  async isFocused(): Promise<boolean> {
    return this.here && typeof document !== "undefined" && document.hasFocus();
  }
  async isVisible(): Promise<boolean> {
    return (await win.getInfo({ label: this.label })).visible;
  }
  async isMinimized(): Promise<boolean> {
    return this.here && typeof document !== "undefined" && document.visibilityState === "hidden";
  }
  async isMaximized(): Promise<boolean> {
    return (await win.getInfo({ label: this.label })).maximized;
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
  async setTheme(theme: Theme | null): Promise<void> {
    await win.setTheme({ label: this.label, theme: theme ?? "system" });
  }
  async setSize(size: LogicalSize | PhysicalSize | Size): Promise<void> {
    const s = logical(size);
    await win.setSize({ label: this.label, width: Math.round(s.width), height: Math.round(s.height) });
  }
  async maximize(): Promise<void> {
    await win.setMaximized({ label: this.label, maximized: true });
  }
  async unmaximize(): Promise<void> {
    await win.setMaximized({ label: this.label, maximized: false });
  }
  async toggleMaximize(): Promise<void> {
    await win.toggleMaximize({ label: this.label });
  }
  async startDragging(): Promise<void> {
    // The runtime returns E_UNSUPPORTED outside a mousedown or when the
    // platform has no native drag; it never fakes a successful drag.
    await win.startDragging({ label: this.label });
  }
  async setFocus(): Promise<void> {
    await win.focus({ label: this.label });
  }
  async show(): Promise<void> {
    await win.show({ label: this.label });
  }
  async hide(): Promise<void> {
    await win.hide({ label: this.label });
  }
  async unminimize(): Promise<void> {
    await win.focus({ label: this.label });
  }
  async close(): Promise<void> {
    await win.close({ label: this.label });
  }
  async destroy(): Promise<void> {
    // Tauri: destroy bypasses the close-requested handler.
    await win.close({ label: this.label, force: true });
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
  async onCloseRequested(handler: CloseHandler): Promise<UnlistenFn> {
    if (!this.here) {
      warnOnce("Window.onCloseRequested", "only the current window can listen for close requests");
      return () => {};
    }
    const label = this.label;
    const handlers = closeHandlers.get(label) ?? [];
    handlers.push(handler);
    closeHandlers.set(label, handlers);
    try {
      await acquireCloseGuard(label);
      ensureCloseListener(label);
    } catch (e) {
      const index = handlers.indexOf(handler);
      if (index >= 0) handlers.splice(index, 1);
      if (handlers.length === 0) closeHandlers.delete(label);
      await releaseCloseGuard(label).catch(() => {});
      throw e;
    }
    let active = true;
    return () => {
      if (!active) return;
      active = false;
      const index = handlers.indexOf(handler);
      if (index >= 0) handlers.splice(index, 1);
      if (handlers.length === 0) {
        closeHandlers.delete(label);
        const off = closeListeners.get(label);
        closeListeners.delete(label);
        off?.();
      }
      // Disabling clears a pending request; the window stays open.
      void releaseCloseGuard(label).catch((e: unknown) =>
        warnOnce("Window.onCloseRequested", `could not disable the close guard: ${String(e)}`),
      );
    };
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
  async onDragDropEvent(handler: EventCallback<DragDropEvent>): Promise<UnlistenFn> {
    // Enable without a grant: the runtime keeps the mode already set, so an
    // earlier dragdrop.enable({ grant: "persistent" }) through @tureen/api is
    // not reset. Enable with the grant before or after subscribing.
    await dragdrop.enable().catch(() => warnOnce("dragdrop", "dragdrop:receive is not granted"));
    // Tauri's payload adds the phase to the runtime's events; a platform that
    // reports no position sends 0,0.
    const send =
      (type: DragDropEvent["type"]) =>
      (p: { paths: string[]; position?: { x: number; y: number } }): void =>
        handler({
          event: "tauri://drag-drop",
          id: 0,
          payload: { type, paths: p.paths, position: new PhysicalPosition(p.position?.x ?? 0, p.position?.y ?? 0) },
        });
    const offs = [
      dragdrop.onEnter(send("enter")),
      dragdrop.onOver(send("over")),
      dragdrop.onLeave(send("leave")),
      dragdrop.onDrop(send("drop")),
    ];
    return () => {
      for (const off of offs) off();
    };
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
