// @module @tauri-apps/api/event
// @map listen mapped - Same call; "/" in event names becomes "." because Tureen event names allow only [A-Za-z0-9_.:-].
// @map once mapped - Same call.
// @map emit mapped event:emit Same call; an event scope in capabilities can restrict the names.
// @map emitTo partial event:emit The target must be a window label; other EventTarget kinds are ignored.
// @map TauriEvent partial dragdrop:receive DRAG_DROP maps to dragdrop.drop (dragdrop:receive); other window events never fire.
// @map UnlistenFn mapped - Type.
// @map Event mapped - Type.
// @map EventCallback mapped - Type.
// @map EventName mapped - Type.
// @map EventTarget mapped - Type.
// @map Options mapped - Type.
import { dragdrop, event as tureenEvent, listen as tureenListen } from "@tureen/api";
import { eventName, warnOnce } from "./internal.js";

export type UnlistenFn = () => void;
export type EventName = string;
export type EventTarget =
  | string
  | { kind: "Any" }
  | { kind: "AnyLabel"; label: string }
  | { kind: "App" }
  | { kind: "Window" | "Webview" | "WebviewWindow"; label: string };
export interface Event<T> {
  event: EventName;
  id: number;
  payload: T;
}
export type EventCallback<T> = (event: Event<T>) => void;
export interface Options {
  target?: string | EventTarget;
}

export enum TauriEvent {
  WINDOW_RESIZED = "tauri://resize",
  WINDOW_MOVED = "tauri://move",
  WINDOW_CLOSE_REQUESTED = "tauri://close-requested",
  WINDOW_DESTROYED = "tauri://destroyed",
  WINDOW_FOCUS = "tauri://focus",
  WINDOW_BLUR = "tauri://blur",
  WINDOW_SCALE_FACTOR_CHANGED = "tauri://scale-change",
  WINDOW_THEME_CHANGED = "tauri://theme-changed",
  WINDOW_CREATED = "tauri://window-created",
  WEBVIEW_CREATED = "tauri://webview-created",
  DRAG_ENTER = "tauri://drag-enter",
  DRAG_OVER = "tauri://drag-over",
  DRAG_DROP = "tauri://drag-drop",
  DRAG_LEAVE = "tauri://drag-leave",
}

let ids = 0;

export async function listen<T>(event: EventName, handler: EventCallback<T>, _options?: Options): Promise<UnlistenFn> {
  const id = ++ids;
  if (event === TauriEvent.DRAG_DROP) {
    await dragdrop.enable().catch(() => warnOnce("dragdrop", "dragdrop:receive is not granted"));
    return dragdrop.onDrop((p) =>
      handler({ event, id, payload: { type: "drop", paths: p.paths, position: { x: 0, y: 0 } } as T }),
    );
  }
  if (event.startsWith("tauri://")) {
    warnOnce(event, "Tauri window events are not implemented in Tureen; the listener never fires");
    return () => {};
  }
  return tureenListen<T>(eventName(event), (payload) => handler({ event, id, payload }));
}

export async function once<T>(event: EventName, handler: EventCallback<T>, options?: Options): Promise<UnlistenFn> {
  let off: UnlistenFn = () => {};
  let done = false;
  off = await listen<T>(
    event,
    (e) => {
      if (done) return;
      done = true;
      off();
      handler(e);
    },
    options,
  );
  return off;
}

export async function emit(event: string, payload?: unknown): Promise<void> {
  await tureenEvent.emit({ name: eventName(event), payload: payload ?? null });
}

export async function emitTo(target: string | EventTarget, event: string, payload?: unknown): Promise<void> {
  const label = typeof target === "string" ? target : "label" in target ? target.label : undefined;
  await tureenEvent.emit({ name: eventName(event), payload: payload ?? null, ...(label ? { target: label } : {}) });
}
