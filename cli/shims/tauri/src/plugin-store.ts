// @module @tauri-apps/plugin-store
// @map load mapped store:read The file name becomes the store name ("settings.json" -> "settings"); list it in capabilities[].scopes.store.
// @map getStore mapped store:read Same as load.
// @map Store partial store:write get, set, has, delete, clear, reset, keys, values, entries, length; writes persist at once, save and reload do nothing.
// @map LazyStore partial store:write Same as Store.
// @map StoreOptions partial - Type; defaults apply, autoSave and serializers are ignored.
import { store } from "@tureen/api";

export interface StoreOptions {
  defaults?: Record<string, unknown>;
  autoSave?: boolean | number;
  createNew?: boolean;
  overrideDefaults?: boolean;
  [option: string]: unknown;
}

/** Tureen store names allow [A-Za-z0-9_-]{1,64}: "dir/settings.json" -> "settings". */
export function storeName(path: string): string {
  const base = path.split(/[\\/]/).pop() ?? path;
  const name = base.replace(/\.[^.]*$/, "").replace(/[^A-Za-z0-9_-]/g, "_").slice(0, 64);
  return name || "default";
}

type KeyListener = { key?: string; cb: (...args: unknown[]) => void };

export class Store {
  readonly name: string;
  private listeners = new Set<KeyListener>();
  constructor(readonly path: string, private options: StoreOptions = {}) {
    this.name = storeName(path);
  }
  static async load(path: string, options?: StoreOptions): Promise<Store> {
    return new Store(path, options);
  }
  static async get(path: string): Promise<Store | null> {
    return new Store(path);
  }
  get rid(): number {
    return 0;
  }
  private notify(key: string, value: unknown) {
    for (const l of this.listeners) {
      if (l.key === undefined) l.cb(key, value);
      else if (l.key === key) l.cb(value);
    }
  }
  async set(key: string, value: unknown): Promise<void> {
    await store.set({ key, value, store: this.name });
    this.notify(key, value);
  }
  async get<T>(key: string): Promise<T | undefined> {
    const value = await store.get({ key, store: this.name });
    if (value === null || value === undefined) return this.options.defaults?.[key] as T | undefined;
    return value as T;
  }
  async has(key: string): Promise<boolean> {
    return (await store.keys({ store: this.name })).includes(key);
  }
  async delete(key: string): Promise<boolean> {
    const removed = await store.delete({ key, store: this.name });
    if (removed) this.notify(key, undefined);
    return removed;
  }
  async clear(): Promise<void> {
    await store.clear({ store: this.name });
  }
  async reset(): Promise<void> {
    await store.clear({ store: this.name });
    for (const [k, v] of Object.entries(this.options.defaults ?? {})) await store.set({ key: k, value: v, store: this.name });
  }
  async keys(): Promise<string[]> {
    return store.keys({ store: this.name });
  }
  async values<T>(): Promise<T[]> {
    return Promise.all((await this.keys()).map((k) => this.get<T>(k) as Promise<T>));
  }
  async entries<T>(): Promise<Array<[key: string, value: T]>> {
    const keys = await this.keys();
    return Promise.all(keys.map(async (k) => [k, (await this.get<T>(k)) as T] as [string, T]));
  }
  async length(): Promise<number> {
    return (await this.keys()).length;
  }
  async reload(): Promise<void> {}
  async save(): Promise<void> {}
  async close(): Promise<void> {}
  async onKeyChange<T>(key: string, cb: (value: T | undefined) => void): Promise<() => void> {
    const l: KeyListener = { key, cb: cb as (...args: unknown[]) => void };
    this.listeners.add(l);
    return () => this.listeners.delete(l);
  }
  async onChange<T>(cb: (key: string, value: T | undefined) => void): Promise<() => void> {
    const l: KeyListener = { cb: cb as (...args: unknown[]) => void };
    this.listeners.add(l);
    return () => this.listeners.delete(l);
  }
}

export class LazyStore extends Store {
  async init(): Promise<void> {}
}

export function load(path: string, options?: StoreOptions): Promise<Store> {
  return Store.load(path, options);
}

export function getStore(path: string): Promise<Store | null> {
  return Store.get(path);
}
