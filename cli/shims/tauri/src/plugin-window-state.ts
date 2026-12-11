// @module @tauri-apps/plugin-window-state
// @map saveWindowState partial window:read Saves the size of the current window in localStorage; position and maximized state are not implemented.
// @map restoreStateCurrent partial window:modify Restores the saved size of the current window.
// @map restoreState partial window:modify Restores the saved size of a window by label.
// @map filename mapped - Returns the localStorage key prefix.
// @map StateFlags mapped - Enum; only SIZE applies.
import { window as win } from "@tureen/api";
import { currentLabel, labelReady } from "./internal.js";

export enum StateFlags {
  SIZE = 1 << 0,
  POSITION = 1 << 1,
  MAXIMIZED = 1 << 2,
  VISIBLE = 1 << 3,
  DECORATIONS = 1 << 4,
  FULLSCREEN = 1 << 5,
  ALL = SIZE | POSITION | MAXIMIZED | VISIBLE | DECORATIONS | FULLSCREEN,
}
const PREFIX = "tureen-window-state:";

export async function filename(): Promise<string> {
  return PREFIX;
}

export async function saveWindowState(_flags: StateFlags = StateFlags.ALL): Promise<void> {
  await labelReady;
  for (const w of await win.list()) localStorage.setItem(PREFIX + w.label, JSON.stringify({ width: w.width, height: w.height }));
}

export async function restoreState(label: string, _flags: StateFlags = StateFlags.ALL): Promise<void> {
  const raw = localStorage.getItem(PREFIX + label);
  if (!raw) return;
  const { width, height } = JSON.parse(raw) as { width: number; height: number };
  if (width >= 100 && height >= 100) await win.setSize({ label, width, height });
}

export async function restoreStateCurrent(flags: StateFlags = StateFlags.ALL): Promise<void> {
  await restoreState(await labelReady.then(() => currentLabel), flags);
}
