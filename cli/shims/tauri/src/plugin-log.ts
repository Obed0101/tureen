// @module @tauri-apps/plugin-log
// @map trace mapped log:write log.write with level trace.
// @map debug mapped log:write log.write with level debug.
// @map info mapped log:write log.write with level info.
// @map warn mapped log:write log.write with level warn.
// @map error mapped log:write log.write with level error.
// @map attachConsole partial - Returns a detach function; runtime logs are read with tureen logs, not forwarded to the console.
// @map attachLogger partial - Returns a detach function; runtime logs are not forwarded to the page.
// @map LogOptions mapped - Type; file, line and keyValues go to fields.
// @map LogLevel mapped - Enum.
import { log } from "@tureen/api";

export enum LogLevel {
  Trace = 1,
  Debug = 2,
  Info = 3,
  Warn = 4,
  Error = 5,
}
export interface LogOptions {
  file?: string;
  line?: number;
  keyValues?: Record<string, string | undefined>;
}

function write(level: "trace" | "debug" | "info" | "warn" | "error", message: string, options?: LogOptions) {
  const fields = options && (options.file || options.line || options.keyValues)
    ? { ...options.keyValues, ...(options.file ? { file: options.file } : {}), ...(options.line ? { line: options.line } : {}) }
    : undefined;
  return log.write({ level, message, ...(fields ? { fields } : {}) }).then(() => undefined);
}

export const trace = (message: string, options?: LogOptions) => write("trace", message, options);
export const debug = (message: string, options?: LogOptions) => write("debug", message, options);
export const info = (message: string, options?: LogOptions) => write("info", message, options);
export const warn = (message: string, options?: LogOptions) => write("warn", message, options);
export const error = (message: string, options?: LogOptions) => write("error", message, options);

export async function attachConsole(): Promise<() => void> {
  return () => {};
}
export async function attachLogger(_fn: (record: { level: LogLevel; message: string }) => void): Promise<() => void> {
  return () => {};
}
