// @module @tauri-apps/api/tray
// @map TrayIcon partial tray:set One tray icon: tooltip, menu and click action; the icon must be PNG bytes or a page URL; title, temp dir and template icons are ignored.
// @map TrayIconOptions partial - Type; id, icon, menu, tooltip and action apply.
// @map TrayIconEvent partial - Type; only Click events with button Left.
import { tray as t } from "@tureen/api";
import { Menu, dispatch } from "./menu.js";
import { warnOnce } from "./internal.js";

export type TrayIconEvent = {
  type: "Click";
  id: string;
  button: "Left";
  buttonState: "Up";
  position: { x: number; y: number };
  rect: { position: { x: number; y: number }; size: { width: number; height: number } };
};
export interface TrayIconOptions {
  id?: string;
  icon?: string | Uint8Array | ArrayBuffer | number[] | { png(): Promise<Uint8Array> };
  menu?: Menu;
  tooltip?: string;
  title?: string;
  action?: (event: TrayIconEvent) => void;
  [option: string]: unknown;
}

let current: TrayIcon | null = null;
let hooked = false;

async function png(icon: TrayIconOptions["icon"]): Promise<Uint8Array> {
  if (icon instanceof Uint8Array) return icon;
  if (icon instanceof ArrayBuffer) return new Uint8Array(icon);
  if (Array.isArray(icon)) return new Uint8Array(icon);
  if (typeof icon === "string") return new Uint8Array(await (await fetch(icon)).arrayBuffer());
  if (icon && typeof icon === "object" && "png" in icon) return icon.png();
  throw new Error("tray icon: pass PNG bytes or the URL of a PNG in the page assets");
}

export class TrayIcon {
  id: string;
  private opts: TrayIconOptions;
  private icon?: Uint8Array;
  constructor(opts: TrayIconOptions) {
    this.id = opts.id ?? "main";
    this.opts = { ...opts };
  }
  static async new(opts: TrayIconOptions = {}): Promise<TrayIcon> {
    const tray = new TrayIcon(opts);
    if (current) warnOnce("TrayIcon.new", "one tray icon only; the previous one is replaced");
    current = tray;
    if (!hooked) {
      hooked = true;
      t.onMenu((e) => dispatch(e.id));
      t.onClick(() =>
        current?.opts.action?.({
          type: "Click", id: current.id, button: "Left", buttonState: "Up", position: { x: 0, y: 0 },
          rect: { position: { x: 0, y: 0 }, size: { width: 0, height: 0 } },
        }),
      );
    }
    await tray.apply();
    return tray;
  }
  static async getById(id: string): Promise<TrayIcon | null> {
    return current?.id === id ? current : null;
  }
  static async removeById(id: string): Promise<void> {
    if (current?.id === id) await current.close();
  }
  private async apply(): Promise<void> {
    this.icon ??= await png(this.opts.icon);
    await t.set({ tooltip: this.opts.tooltip, items: this.opts.menu?.itemList() ?? [] }, this.icon);
  }
  async setIcon(icon: TrayIconOptions["icon"] | null): Promise<void> {
    if (icon) this.icon = await png(icon);
    await this.apply();
  }
  async setMenu(menu: Menu | null): Promise<void> {
    this.opts.menu = menu ?? undefined;
    await this.apply();
  }
  async setTooltip(tooltip: string | null): Promise<void> {
    this.opts.tooltip = tooltip ?? undefined;
    await this.apply();
  }
  async setTitle(): Promise<void> {
    warnOnce("TrayIcon.setTitle", "tray titles are not implemented");
  }
  async setVisible(visible: boolean): Promise<void> {
    if (visible) await this.apply();
    else await t.remove();
  }
  async setTempDirPath(): Promise<void> {}
  async setIconAsTemplate(): Promise<void> {}
  async setMenuOnLeftClick(): Promise<void> {}
  async setShowMenuOnLeftClick(): Promise<void> {}
  async close(): Promise<void> {
    if (current === this) current = null;
    await t.remove();
  }
}
