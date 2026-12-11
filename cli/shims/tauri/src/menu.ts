// @module @tauri-apps/api/menu
// @map Menu partial menu:set setAsWindowMenu and popup map to menu.setWindowMenu and menu.popup; setAsAppMenu sets the window menu.
// @map MenuItem partial menu:set id, text, enabled, accelerator and action; later changes need setAsWindowMenu again.
// @map Submenu partial menu:set Nested items.
// @map CheckMenuItem partial menu:set checked is sent when the menu is set.
// @map PredefinedMenuItem partial menu:set Separator, and Copy, Cut, Paste, SelectAll, Undo, Redo, Quit and CloseWindow done in the page.
// @map IconMenuItem partial menu:set The icon is ignored.
// @map MenuItemOptions mapped - Type.
// @map SubmenuOptions mapped - Type.
// @map MenuOptions mapped - Type.
// @map CheckMenuItemOptions mapped - Type.
// @map PredefinedMenuItemOptions mapped - Type.
import { app, menu as m, window as win } from "@tureen/api";
import { currentLabel, warnOnce } from "./internal.js";

type Action = (id: string) => void;
type Item = { id?: string; label: string; enabled?: boolean; checked?: boolean; accelerator?: string; items?: Item[] };
const actions = new Map<string, Action>();
let listening = false;
let next = 0;

/** Runs the action of a clicked item; also used by the tray shim. */
export function dispatch(id: string): void {
  actions.get(id)?.(id);
}

function ensureListener() {
  if (listening) return;
  listening = true;
  m.onClick((e) => dispatch(e.id));
}

export interface MenuItemOptions {
  id?: string;
  text: string;
  enabled?: boolean;
  accelerator?: string;
  action?: Action;
}
export interface CheckMenuItemOptions extends MenuItemOptions {
  checked?: boolean;
}
export interface IconMenuItemOptions extends MenuItemOptions {
  icon?: unknown;
}
export interface SubmenuOptions {
  id?: string;
  text: string;
  enabled?: boolean;
  items?: MenuEntry[];
}
export interface MenuOptions {
  id?: string;
  items?: MenuEntry[];
}
export interface PredefinedMenuItemOptions {
  item: string | { About: unknown };
  text?: string;
}
type MenuEntry = MenuItem | CheckMenuItem | IconMenuItem | Submenu | PredefinedMenuItem | MenuItemOptions | SubmenuOptions;

class Base {
  id: string;
  label: string;
  enabled: boolean;
  accelerator?: string;
  constructor(o: { id?: string; text?: string; enabled?: boolean; accelerator?: string; action?: Action }) {
    this.id = o.id ?? `menu-${++next}`;
    this.label = o.text ?? "";
    this.enabled = o.enabled ?? true;
    this.accelerator = o.accelerator;
    if (o.action) actions.set(this.id, o.action);
  }
  async text(): Promise<string> {
    return this.label;
  }
  async setText(text: string): Promise<void> {
    this.label = text;
  }
  async isEnabled(): Promise<boolean> {
    return this.enabled;
  }
  async setEnabled(enabled: boolean): Promise<void> {
    this.enabled = enabled;
  }
  async setAccelerator(accelerator: string | null): Promise<void> {
    this.accelerator = accelerator ?? undefined;
  }
  async close(): Promise<void> {
    actions.delete(this.id);
  }
  toItem(): Item {
    return { id: this.id, label: this.label || this.id, enabled: this.enabled, ...(this.accelerator ? { accelerator: this.accelerator } : {}) };
  }
}

export class MenuItem extends Base {
  static async new(o: MenuItemOptions): Promise<MenuItem> {
    return new MenuItem(o);
  }
}
export class IconMenuItem extends Base {
  static async new(o: IconMenuItemOptions): Promise<IconMenuItem> {
    return new IconMenuItem(o);
  }
  async setIcon(): Promise<void> {
    warnOnce("IconMenuItem.setIcon", "menu icons are not implemented");
  }
}
export class CheckMenuItem extends Base {
  checked: boolean;
  constructor(o: CheckMenuItemOptions) {
    super(o);
    this.checked = o.checked ?? false;
  }
  static async new(o: CheckMenuItemOptions): Promise<CheckMenuItem> {
    return new CheckMenuItem(o);
  }
  async isChecked(): Promise<boolean> {
    return this.checked;
  }
  async setChecked(checked: boolean): Promise<void> {
    this.checked = checked;
  }
  override toItem(): Item {
    return { ...super.toItem(), checked: this.checked };
  }
}

const EDIT: Record<string, () => void> = {
  Copy: () => document.execCommand("copy"),
  Cut: () => document.execCommand("cut"),
  Paste: () => document.execCommand("paste"),
  SelectAll: () => document.execCommand("selectAll"),
  Undo: () => document.execCommand("undo"),
  Redo: () => document.execCommand("redo"),
  Quit: () => void app.exit({ code: 0 }),
  CloseWindow: () => void win.close({ label: currentLabel }),
};

export class PredefinedMenuItem extends Base {
  kind: string;
  constructor(o: PredefinedMenuItemOptions) {
    const kind = typeof o.item === "string" ? o.item : "About";
    super({ text: o.text ?? kind });
    this.kind = kind;
    const run = EDIT[kind];
    if (run) actions.set(this.id, run);
    else if (kind !== "Separator") warnOnce(`PredefinedMenuItem ${kind}`, "shown as a plain item without a native action");
  }
  static async new(o: PredefinedMenuItemOptions): Promise<PredefinedMenuItem> {
    return new PredefinedMenuItem(o);
  }
  override toItem(): Item {
    return this.kind === "Separator" ? { label: "-" } : super.toItem();
  }
}

function entry(e: MenuEntry): Base {
  if (e instanceof Base) return e;
  return "items" in e ? new Submenu(e as SubmenuOptions) : new MenuItem(e as MenuItemOptions);
}

class Container extends Base {
  entries: Base[];
  constructor(o: { id?: string; text?: string; enabled?: boolean; items?: MenuEntry[] }) {
    super(o);
    this.entries = (o.items ?? []).map(entry);
  }
  async append(items: MenuEntry | MenuEntry[]): Promise<void> {
    this.entries.push(...(Array.isArray(items) ? items : [items]).map(entry));
  }
  async prepend(items: MenuEntry | MenuEntry[]): Promise<void> {
    this.entries.unshift(...(Array.isArray(items) ? items : [items]).map(entry));
  }
  async insert(items: MenuEntry | MenuEntry[], position: number): Promise<void> {
    this.entries.splice(position, 0, ...(Array.isArray(items) ? items : [items]).map(entry));
  }
  async remove(item: Base): Promise<void> {
    this.entries = this.entries.filter((x) => x !== item);
  }
  async removeAt(position: number): Promise<Base | null> {
    return this.entries.splice(position, 1)[0] ?? null;
  }
  async items(): Promise<Base[]> {
    return [...this.entries];
  }
  async get(id: string): Promise<Base | null> {
    for (const x of this.entries) {
      if (x.id === id) return x;
      if (x instanceof Container) {
        const found = await x.get(id);
        if (found) return found;
      }
    }
    return null;
  }
  itemList(): Item[] {
    return this.entries.map((x) => x.toItem());
  }
}

export class Submenu extends Container {
  static async new(o: SubmenuOptions): Promise<Submenu> {
    return new Submenu(o);
  }
  override toItem(): Item {
    return { label: this.label || this.id, enabled: this.enabled, items: this.itemList() };
  }
}

export class Menu extends Container {
  static async new(o: MenuOptions = {}): Promise<Menu> {
    return new Menu(o);
  }
  static async default(): Promise<Menu> {
    return new Menu({});
  }
  async setAsWindowMenu(): Promise<Menu | null> {
    ensureListener();
    await m.setWindowMenu({ items: this.itemList() });
    return this;
  }
  async setAsAppMenu(): Promise<Menu | null> {
    warnOnce("Menu.setAsAppMenu", "no application menu; set as the window menu");
    return this.setAsWindowMenu();
  }
  async popup(_at?: unknown): Promise<void> {
    const id = await m.popup({ items: this.itemList() });
    if (id) dispatch(id);
  }
}
