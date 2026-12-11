// @module @tauri-apps/plugin-dialog
// @map open mapped dialog:open Same result shape; each chosen path becomes a session grant for fs.
// @map save mapped dialog:save Same result shape; the path becomes a session grant for fs.
// @map message partial dialog:message Custom button labels are ignored.
// @map ask partial dialog:message dialog.confirm; custom button labels are ignored.
// @map confirm partial dialog:message dialog.confirm; custom button labels are ignored.
// @map OpenDialogOptions mapped - Type.
// @map SaveDialogOptions mapped - Type.
// @map MessageDialogOptions mapped - Type.
// @map ConfirmDialogOptions mapped - Type.
// @map DialogFilter mapped - Type.
import { dialog } from "@tureen/api";

export interface DialogFilter {
  name: string;
  extensions: string[];
}
export interface OpenDialogOptions {
  title?: string;
  filters?: DialogFilter[];
  defaultPath?: string;
  multiple?: boolean;
  directory?: boolean;
  recursive?: boolean;
  canCreateDirectories?: boolean;
}
export interface SaveDialogOptions {
  title?: string;
  filters?: DialogFilter[];
  defaultPath?: string;
  canCreateDirectories?: boolean;
}
type Kind = "info" | "warning" | "error";
export interface MessageDialogOptions {
  title?: string;
  kind?: Kind;
  okLabel?: string;
}
export interface ConfirmDialogOptions {
  title?: string;
  kind?: Kind;
  okLabel?: string;
  cancelLabel?: string;
}

type OpenResult<T extends OpenDialogOptions> = T["multiple"] extends true ? string[] | null : string | null;

export async function open<T extends OpenDialogOptions>(options: T = {} as T): Promise<OpenResult<T>> {
  const paths = await dialog.open({
    title: options.title,
    directory: options.directory,
    multiple: options.multiple,
    defaultPath: options.defaultPath,
    filters: options.filters,
  });
  if (!paths.length) return null as OpenResult<T>;
  return (options.multiple ? paths : paths[0]) as OpenResult<T>;
}

export async function save(options: SaveDialogOptions = {}): Promise<string | null> {
  const path = await dialog.save({ title: options.title, defaultPath: options.defaultPath, filters: options.filters });
  return path || null;
}

function opts(options?: string | MessageDialogOptions): MessageDialogOptions {
  return typeof options === "string" ? { title: options } : options ?? {};
}

export async function message(text: string, options?: string | MessageDialogOptions): Promise<void> {
  const o = opts(options);
  await dialog.message({ message: text, title: o.title, kind: o.kind });
}

export async function ask(text: string, options?: string | ConfirmDialogOptions): Promise<boolean> {
  const o = opts(options);
  return dialog.confirm({ message: text, title: o.title, kind: o.kind });
}

export async function confirm(text: string, options?: string | ConfirmDialogOptions): Promise<boolean> {
  return ask(text, options);
}
