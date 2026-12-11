// @module @tauri-apps/plugin-sql
// @map default not-implemented - The sql module is not implemented: Database.load rejects; use store, a native operation or a declared process command.
// @map QueryResult mapped - Type.
import { notImplemented } from "./internal.js";

export interface QueryResult {
  rowsAffected: number;
  lastInsertId?: number;
}

export default class Database {
  constructor(public path: string) {}
  static load(path: string): Promise<Database> {
    return notImplemented(`Database.load(${path})`, "the sql module is not implemented");
  }
  static get(path: string): Database {
    return new Database(path);
  }
  execute(_query: string, _values?: unknown[]): Promise<QueryResult> {
    return notImplemented("Database.execute", "the sql module is not implemented");
  }
  select<T>(_query: string, _values?: unknown[]): Promise<T> {
    return notImplemented("Database.select", "the sql module is not implemented");
  }
  close(_db?: string): Promise<boolean> {
    return Promise.resolve(true);
  }
}
