// @module @tauri-apps/plugin-global-shortcut
// @map register partial - In-page fallback: fires only while a window of the app has keyboard focus; system-wide shortcuts are not implemented.
// @map registerAll partial - In-page fallback, as register.
// @map unregister mapped - Removes the in-page shortcut.
// @map unregisterAll mapped - Removes every in-page shortcut.
// @map isRegistered mapped - In-page registrations.
// @map ShortcutEvent mapped - Type.
// @map ShortcutHandler mapped - Type.
import { warnOnce } from "./internal.js";

export interface ShortcutEvent {
  shortcut: string;
  id: number;
  state: "Released" | "Pressed";
}
export type ShortcutHandler = (event: ShortcutEvent) => void;

const shortcuts = new Map<string, { handler: ShortcutHandler; test: (e: KeyboardEvent) => boolean }>();
let ids = 0;
let hooked = false;
const mac = typeof navigator !== "undefined" && /Mac/.test(navigator.platform);

function parse(accelerator: string): (e: KeyboardEvent) => boolean {
  const parts = accelerator.split("+").map((x) => x.trim().toLowerCase());
  const key = parts.pop() ?? "";
  const want = { ctrl: false, shift: false, alt: false, meta: false };
  for (const p of parts) {
    if (p === "shift") want.shift = true;
    else if (p === "alt" || p === "option") want.alt = true;
    else if (p === "ctrl" || p === "control") want.ctrl = true;
    else if (p === "super" || p === "cmd" || p === "command" || p === "meta") want.meta = true;
    else if (p === "commandorcontrol" || p === "cmdorctrl" || p === "commandorctrl" || p === "cmdorcontrol") {
      if (mac) want.meta = true;
      else want.ctrl = true;
    }
  }
  const code = key.length === 1 ? (/[a-z]/.test(key) ? `key${key}` : /[0-9]/.test(key) ? `digit${key}` : "") : key;
  return (e) =>
    e.ctrlKey === want.ctrl && e.shiftKey === want.shift && e.altKey === want.alt && e.metaKey === want.meta &&
    (e.key.toLowerCase() === key || e.code.toLowerCase() === code || e.code.toLowerCase() === key);
}

function hook() {
  if (hooked || typeof addEventListener !== "function") return;
  hooked = true;
  const fire = (state: "Pressed" | "Released") => (e: KeyboardEvent) => {
    for (const [shortcut, s] of shortcuts)
      if (s.test(e)) {
        if (state === "Pressed") e.preventDefault();
        s.handler({ shortcut, id: ++ids, state });
      }
  };
  addEventListener("keydown", fire("Pressed"), true);
  addEventListener("keyup", fire("Released"), true);
}

export async function register(shortcuts_: string | string[], handler: ShortcutHandler): Promise<void> {
  warnOnce("global-shortcut", "system-wide shortcuts are not implemented; the shortcut works only while the window has focus");
  hook();
  for (const s of Array.isArray(shortcuts_) ? shortcuts_ : [shortcuts_]) shortcuts.set(s, { handler, test: parse(s) });
}

export const registerAll = register;

export async function unregister(shortcuts_: string | string[]): Promise<void> {
  for (const s of Array.isArray(shortcuts_) ? shortcuts_ : [shortcuts_]) shortcuts.delete(s);
}

export async function unregisterAll(): Promise<void> {
  shortcuts.clear();
}

export async function isRegistered(shortcut: string): Promise<boolean> {
  return shortcuts.has(shortcut);
}
