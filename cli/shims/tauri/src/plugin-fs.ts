// @module @tauri-apps/plugin-fs
// @map readTextFile mapped fs:read Same call; baseDir resolves through the path module.
// @map readFile mapped fs:read Same call; baseDir resolves through the path module.
// @map writeTextFile mapped fs:write Same call; append and createNew apply.
// @map writeFile mapped fs:write Same call; append and createNew apply; ReadableStream data is buffered.
// @map exists mapped fs:read Same call.
// @map stat partial fs:read isFile, isDirectory, isSymlink, size, mtime and readonly; other fields are null.
// @map lstat partial fs:read Same as stat.
// @map readDir mapped fs:read name, isFile, isDirectory and isSymlink.
// @map mkdir mapped fs:write Same call.
// @map remove mapped fs:write Same call.
// @map rename mapped fs:write Same call; both paths may use their own baseDir.
// @map copyFile mapped fs:write Same call.
// @map watch partial fs:read Debounced fs.watch; events carry paths and a create, modify or remove kind.
// @map watchImmediate partial fs:read Same as watch: the runtime debounces.
// @map readTextFileLines partial fs:read Reads the whole file, then yields lines.
// @map truncate partial fs:write Reads and rewrites the file in the page.
// @map open partial fs:read Returns a FileHandle over whole-file reads and writes.
// @map create partial fs:write Returns a FileHandle over an empty file.
// @map size mapped fs:read stat().size.
// @map FileHandle partial - read, write, seek, stat, truncate and close in the page; no locking.
// @map BaseDirectory partial - Same values as @tauri-apps/api/path.
// @map SeekMode mapped - Enum.
// @map FileInfo mapped - Type.
// @map DirEntry mapped - Type.
// @map WatchEvent partial - Type.
// @map UnwatchFn mapped - Type.
import { fs } from "@tureen/api";
import { BaseDirectory, baseDir, join } from "./path.js";

export { BaseDirectory };
export enum SeekMode {
  Start = 0,
  Current = 1,
  End = 2,
}
export interface FileInfo {
  isFile: boolean;
  isDirectory: boolean;
  isSymlink: boolean;
  size: number;
  mtime: Date | null;
  atime: Date | null;
  birthtime: Date | null;
  readonly: boolean;
  fileAttributes: number | null;
  dev: number | null;
  ino: number | null;
  mode: number | null;
  nlink: number | null;
  uid: number | null;
  gid: number | null;
  rdev: number | null;
  blksize: number | null;
  blocks: number | null;
}
export interface DirEntry {
  name: string;
  isDirectory: boolean;
  isFile: boolean;
  isSymlink: boolean;
}
export interface Options {
  baseDir?: BaseDirectory;
}
export interface WriteFileOptions extends Options {
  append?: boolean;
  create?: boolean;
  createNew?: boolean;
  mode?: number;
}
export interface MkdirOptions extends Options {
  recursive?: boolean;
  mode?: number;
}
export interface RemoveOptions extends Options {
  recursive?: boolean;
}
export interface RenameOptions {
  oldPathBaseDir?: BaseDirectory;
  newPathBaseDir?: BaseDirectory;
}
export interface CopyFileOptions {
  fromPathBaseDir?: BaseDirectory;
  toPathBaseDir?: BaseDirectory;
}
export interface WatchOptions extends Options {
  recursive?: boolean;
  delayMs?: number;
}
export type WatchEventKind = { create: unknown } | { modify: unknown } | { remove: unknown } | "any" | "other";
export interface WatchEvent {
  type: WatchEventKind;
  paths: string[];
  attrs: unknown;
}
export type UnwatchFn = () => void;

type PathLike = string | URL;

async function resolve(path: PathLike, base?: BaseDirectory): Promise<string> {
  const p = path instanceof URL ? decodeURIComponent(path.pathname) : path;
  return base === undefined ? p : join(await baseDir(base), p);
}

function info(s: { type: string; size: number; mtimeMs: number; readonly: boolean }): FileInfo {
  return {
    isFile: s.type === "file",
    isDirectory: s.type === "dir",
    isSymlink: s.type === "symlink",
    size: s.size,
    mtime: s.mtimeMs ? new Date(s.mtimeMs) : null,
    atime: null,
    birthtime: null,
    readonly: s.readonly,
    fileAttributes: null,
    dev: null,
    ino: null,
    mode: null,
    nlink: null,
    uid: null,
    gid: null,
    rdev: null,
    blksize: null,
    blocks: null,
  };
}

export async function readTextFile(path: PathLike, options?: Options): Promise<string> {
  return fs.readTextFile({ path: await resolve(path, options?.baseDir) });
}

export async function readFile(path: PathLike, options?: Options): Promise<Uint8Array> {
  return fs.readFile({ path: await resolve(path, options?.baseDir) });
}

export async function readTextFileLines(path: PathLike, options?: Options): Promise<AsyncIterableIterator<string>> {
  const lines = (await readTextFile(path, options)).split(/\r?\n/);
  if (lines.length && lines[lines.length - 1] === "") lines.pop();
  return (async function* () {
    yield* lines;
  })();
}

export async function writeTextFile(path: PathLike, data: string, options?: WriteFileOptions): Promise<void> {
  await fs.writeTextFile({
    path: await resolve(path, options?.baseDir),
    contents: data,
    ...(options?.append ? { append: true } : {}),
    ...(options?.createNew ? { createNew: true } : {}),
  });
}

async function bytesOf(data: Uint8Array | ReadableStream<Uint8Array>): Promise<Uint8Array> {
  if (data instanceof Uint8Array) return data;
  return new Uint8Array(await new Response(data).arrayBuffer());
}

export async function writeFile(path: PathLike, data: Uint8Array | ReadableStream<Uint8Array>, options?: WriteFileOptions): Promise<void> {
  await fs.writeFile(
    {
      path: await resolve(path, options?.baseDir),
      ...(options?.append ? { append: true } : {}),
      ...(options?.createNew ? { createNew: true } : {}),
    },
    await bytesOf(data),
  );
}

export async function exists(path: PathLike, options?: Options): Promise<boolean> {
  return fs.exists({ path: await resolve(path, options?.baseDir) });
}

export async function stat(path: PathLike, options?: Options): Promise<FileInfo> {
  return info(await fs.stat({ path: await resolve(path, options?.baseDir) }));
}

export const lstat = stat;

export async function size(path: PathLike, options?: Options): Promise<number> {
  return (await stat(path, options)).size;
}

export async function readDir(path: PathLike, options?: Options): Promise<DirEntry[]> {
  const list = await fs.readDir({ path: await resolve(path, options?.baseDir) });
  return list.map((e) => ({ name: e.name, isDirectory: e.type === "dir", isFile: e.type === "file", isSymlink: e.type === "symlink" }));
}

export async function mkdir(path: PathLike, options?: MkdirOptions): Promise<void> {
  await fs.mkdir({ path: await resolve(path, options?.baseDir), ...(options?.recursive ? { recursive: true } : {}) });
}

export async function remove(path: PathLike, options?: RemoveOptions): Promise<void> {
  await fs.remove({ path: await resolve(path, options?.baseDir), ...(options?.recursive ? { recursive: true } : {}) });
}

export async function rename(oldPath: PathLike, newPath: PathLike, options?: RenameOptions): Promise<void> {
  await fs.rename({ from: await resolve(oldPath, options?.oldPathBaseDir), to: await resolve(newPath, options?.newPathBaseDir) });
}

export async function copyFile(fromPath: PathLike, toPath: PathLike, options?: CopyFileOptions): Promise<void> {
  await fs.copyFile({
    from: await resolve(fromPath, options?.fromPathBaseDir),
    to: await resolve(toPath, options?.toPathBaseDir),
    overwrite: true,
  });
}

export async function truncate(path: PathLike, len = 0, options?: Options): Promise<void> {
  const p = await resolve(path, options?.baseDir);
  const data = len ? await fs.readFile({ path: p, length: len }) : new Uint8Array();
  const out = new Uint8Array(len);
  out.set(data.subarray(0, len));
  await fs.writeFile({ path: p }, out);
}

export async function watch(paths: PathLike | PathLike[], cb: (event: WatchEvent) => void, options?: WatchOptions): Promise<UnwatchFn> {
  const ids: number[] = [];
  const off = fs.onChange((e) => {
    if (!ids.includes(e.watch)) return;
    for (const c of e.changes) cb({ type: { [c.kind]: { kind: "any" } } as WatchEventKind, paths: [c.path], attrs: {} });
  });
  for (const p of Array.isArray(paths) ? paths : [paths])
    ids.push(await fs.watch({ path: await resolve(p, options?.baseDir), ...(options?.recursive ? { recursive: true } : {}) }));
  return () => {
    off();
    for (const id of ids) void fs.unwatch({ watch: id }).catch(() => undefined);
  };
}

export const watchImmediate = watch;

/** File handle over whole-file operations: Tureen has no open file descriptors in the page. */
export class FileHandle {
  private pos = 0;
  constructor(private path: string, private append = false) {}
  get rid(): number {
    return 0;
  }
  async read(buffer: Uint8Array): Promise<number | null> {
    const data = await fs.readFile({ path: this.path, offset: this.pos, length: buffer.byteLength });
    if (!data.byteLength) return null;
    buffer.set(data);
    this.pos += data.byteLength;
    return data.byteLength;
  }
  async write(data: Uint8Array): Promise<number> {
    if (this.append) {
      await fs.writeFile({ path: this.path, append: true }, data);
      return data.byteLength;
    }
    const old = await fs.readFile({ path: this.path }).catch(() => new Uint8Array());
    const out = new Uint8Array(Math.max(old.byteLength, this.pos + data.byteLength));
    out.set(old);
    out.set(data, this.pos);
    await fs.writeFile({ path: this.path }, out);
    this.pos += data.byteLength;
    return data.byteLength;
  }
  async seek(offset: number, whence: SeekMode): Promise<number> {
    const end = whence === SeekMode.End ? (await fs.stat({ path: this.path })).size : 0;
    this.pos = whence === SeekMode.Start ? offset : whence === SeekMode.Current ? this.pos + offset : end + offset;
    return this.pos;
  }
  async stat(): Promise<FileInfo> {
    return info(await fs.stat({ path: this.path }));
  }
  async truncate(len = 0): Promise<void> {
    await truncate(this.path, len);
  }
  async close(): Promise<void> {}
}

export interface OpenOptions extends Options {
  read?: boolean;
  write?: boolean;
  append?: boolean;
  truncate?: boolean;
  create?: boolean;
  createNew?: boolean;
  mode?: number;
}

export async function open(path: PathLike, options?: OpenOptions): Promise<FileHandle> {
  const p = await resolve(path, options?.baseDir);
  if (options?.createNew) await fs.writeTextFile({ path: p, contents: "", createNew: true });
  else if (options?.truncate || (options?.create && !(await fs.exists({ path: p })))) await fs.writeTextFile({ path: p, contents: "" });
  return new FileHandle(p, !!options?.append);
}

export async function create(path: PathLike, options?: Options): Promise<FileHandle> {
  const p = await resolve(path, options?.baseDir);
  await fs.writeTextFile({ path: p, contents: "" });
  return new FileHandle(p);
}
