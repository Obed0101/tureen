// @module @tauri-apps/api/path
// @map appDataDir mapped path:read Same directory role.
// @map appConfigDir mapped path:read Same directory role.
// @map appCacheDir mapped path:read Same directory role.
// @map appLogDir mapped path:read Same directory role.
// @map appLocalDataDir partial path:read Returns appDataDir: Tureen has no separate local data directory.
// @map homeDir mapped path:read Same directory.
// @map tempDir mapped path:read Same directory.
// @map resourceDir mapped path:read Same directory role.
// @map documentDir mapped path:read Same directory.
// @map downloadDir mapped path:read Same directory.
// @map resolveResource mapped path:read resourceDir joined with the path.
// @map join mapped - Lexical, in the page.
// @map normalize mapped - Lexical, in the page.
// @map resolve partial - Lexical; relative paths are not resolved against a working directory.
// @map dirname mapped - Lexical, in the page.
// @map basename mapped - Lexical, in the page.
// @map extname mapped - Lexical, in the page.
// @map isAbsolute mapped - Lexical, in the page.
// @map sep mapped - From os.info, "/" until it answers.
// @map delimiter mapped - From os.info, ":" until it answers.
// @map BaseDirectory partial - Same values; directories without a Tureen equivalent reject when resolved.
// @map audioDir not-implemented - No such directory in the path module.
// @map cacheDir not-implemented - Use appCacheDir.
// @map configDir not-implemented - Use appConfigDir.
// @map dataDir not-implemented - Use appDataDir.
// @map localDataDir not-implemented - Use appDataDir.
// @map desktopDir not-implemented - No such directory in the path module.
// @map executableDir not-implemented - No such directory in the path module.
// @map fontDir not-implemented - No such directory in the path module.
// @map pictureDir not-implemented - No such directory in the path module.
// @map publicDir not-implemented - No such directory in the path module.
// @map runtimeDir not-implemented - No such directory in the path module.
// @map templateDir not-implemented - No such directory in the path module.
// @map videoDir not-implemented - No such directory in the path module.
import { os, path as p } from "@tureen/api";
import { notImplemented, quietly } from "./internal.js";

export enum BaseDirectory {
  Audio = 1,
  Cache = 2,
  Config = 3,
  Data = 4,
  LocalData = 5,
  Document = 6,
  Download = 7,
  Picture = 8,
  Public = 9,
  Video = 10,
  Resource = 11,
  Temp = 12,
  AppConfig = 13,
  AppData = 14,
  AppLocalData = 15,
  AppCache = 16,
  AppLog = 17,
  Desktop = 18,
  Executable = 19,
  Font = 20,
  Home = 21,
  Runtime = 22,
  Template = 23,
}

let windows = false;
export let sep = "/";
export let delimiter = ":";
void quietly(() => os.info()).then((i) => {
  if (!i) return;
  windows = i.platform === "windows";
  sep = windows ? "\\" : "/";
  delimiter = windows ? ";" : ":";
});

export const appDataDir = () => p.appDataDir();
export const appConfigDir = () => p.appConfigDir();
export const appCacheDir = () => p.appCacheDir();
export const appLogDir = () => p.appLogDir();
export const appLocalDataDir = () => p.appDataDir();
export const homeDir = () => p.homeDir();
export const tempDir = () => p.tempDir();
export const resourceDir = () => p.resourceDir();
export const documentDir = () => p.documentDir();
export const downloadDir = () => p.downloadDir();

const missing = (name: string) => () => notImplemented(name, "no such directory in the Tureen path module");
export const audioDir = missing("audioDir");
export const cacheDir = missing("cacheDir");
export const configDir = missing("configDir");
export const dataDir = missing("dataDir");
export const localDataDir = missing("localDataDir");
export const desktopDir = missing("desktopDir");
export const executableDir = missing("executableDir");
export const fontDir = missing("fontDir");
export const pictureDir = missing("pictureDir");
export const publicDir = missing("publicDir");
export const runtimeDir = missing("runtimeDir");
export const templateDir = missing("templateDir");
export const videoDir = missing("videoDir");

/** Absolute directory of a BaseDirectory value. */
export function baseDir(dir: BaseDirectory): Promise<string> {
  switch (dir) {
    case BaseDirectory.AppConfig: return p.appConfigDir();
    case BaseDirectory.AppData:
    case BaseDirectory.AppLocalData: return p.appDataDir();
    case BaseDirectory.AppCache: return p.appCacheDir();
    case BaseDirectory.AppLog: return p.appLogDir();
    case BaseDirectory.Home: return p.homeDir();
    case BaseDirectory.Temp: return p.tempDir();
    case BaseDirectory.Resource: return p.resourceDir();
    case BaseDirectory.Document: return p.documentDir();
    case BaseDirectory.Download: return p.downloadDir();
    default: return notImplemented(`BaseDirectory.${BaseDirectory[dir] ?? dir}`, "no such directory in the Tureen path module");
  }
}

const isSep = (c: string) => c === "/" || (windows && c === "\\");

export function isAbsolute(path: string): boolean {
  return path.startsWith("/") || (windows && (/^[A-Za-z]:[\\/]/.test(path) || path.startsWith("\\\\")));
}

function normalizeSync(path: string): string {
  if (!path) return ".";
  const s = windows ? path.replace(/\\/g, "/") : path;
  const drive = windows && /^[A-Za-z]:/.test(s) ? s.slice(0, 2) : "";
  const rest = s.slice(drive.length);
  const abs = rest.startsWith("/");
  const out: string[] = [];
  for (const part of rest.split("/")) {
    if (!part || part === ".") continue;
    if (part === "..") {
      if (out.length && out[out.length - 1] !== "..") out.pop();
      else if (!abs) out.push("..");
    } else out.push(part);
  }
  const body = out.join("/");
  const joined = drive + (abs ? "/" : "") + body || (abs ? "/" : ".");
  return windows ? joined.replace(/\//g, "\\") : joined;
}

export async function normalize(path: string): Promise<string> {
  return normalizeSync(path);
}

export async function join(...paths: string[]): Promise<string> {
  return normalizeSync(paths.filter((x) => x !== "").join("/"));
}

export async function resolve(...paths: string[]): Promise<string> {
  let out = "";
  for (const x of paths) out = isAbsolute(x) ? x : out ? `${out}/${x}` : x;
  return normalizeSync(out);
}

export async function dirname(path: string): Promise<string> {
  let end = path.length;
  while (end > 1 && isSep(path[end - 1])) end--;
  let i = end - 1;
  while (i >= 0 && !isSep(path[i])) i--;
  if (i < 0) return ".";
  return i === 0 ? path[0] : path.slice(0, i);
}

export async function basename(path: string, ext?: string): Promise<string> {
  let end = path.length;
  while (end > 1 && isSep(path[end - 1])) end--;
  let i = end - 1;
  while (i >= 0 && !isSep(path[i])) i--;
  const base = path.slice(i + 1, end);
  return ext && base.endsWith(ext) && base !== ext ? base.slice(0, -ext.length) : base;
}

export async function extname(path: string): Promise<string> {
  const base = await basename(path);
  const dot = base.lastIndexOf(".");
  return dot > 0 ? base.slice(dot + 1) : "";
}

export async function resolveResource(resourcePath: string): Promise<string> {
  return join(await p.resourceDir(), resourcePath);
}
