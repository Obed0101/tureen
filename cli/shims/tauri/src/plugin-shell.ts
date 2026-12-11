// @module @tauri-apps/plugin-shell
// @map Command partial process:run Command.create(name, args).execute() and spawn() call process.run and process.spawn; name is a command declared in modules.process.commands (Linux and macOS).
// @map Child partial process:spawn write and kill over process.write and process.kill.
// @map open mapped shell:open shell.open for URLs allowed by capabilities[].scopes.shell.
// @map EventEmitter mapped - Local class.
// @map ChildProcess mapped - Type.
// @map SpawnOptions partial - Type; cwd, env and encoding are fixed by the declared command.
import { process as proc, shell } from "@tureen/api";
import { unsupported, warnOnce } from "./internal.js";

export interface SpawnOptions {
  cwd?: string;
  env?: Record<string, string>;
  encoding?: string;
}
export interface ChildProcess<O = string> {
  code: number | null;
  signal: number | null;
  stdout: O;
  stderr: O;
}
type Listener = (...args: never[]) => void;

export class EventEmitter<E extends Record<string, unknown>> {
  private listeners = new Map<keyof E, Set<Listener>>();
  on<N extends keyof E>(event: N, fn: (arg: E[N]) => void): this {
    if (!this.listeners.has(event)) this.listeners.set(event, new Set());
    this.listeners.get(event)!.add(fn as Listener);
    return this;
  }
  addListener<N extends keyof E>(event: N, fn: (arg: E[N]) => void): this {
    return this.on(event, fn);
  }
  once<N extends keyof E>(event: N, fn: (arg: E[N]) => void): this {
    const wrap = (arg: E[N]) => {
      this.off(event, wrap);
      fn(arg);
    };
    return this.on(event, wrap);
  }
  off<N extends keyof E>(event: N, fn: (arg: E[N]) => void): this {
    this.listeners.get(event)?.delete(fn as Listener);
    return this;
  }
  removeListener<N extends keyof E>(event: N, fn: (arg: E[N]) => void): this {
    return this.off(event, fn);
  }
  removeAllListeners<N extends keyof E>(event?: N): this {
    if (event) this.listeners.delete(event);
    else this.listeners.clear();
    return this;
  }
  emit<N extends keyof E>(event: N, arg: E[N]): boolean {
    const set = this.listeners.get(event);
    for (const fn of set ?? []) (fn as (a: E[N]) => void)(arg);
    return !!set?.size;
  }
  listenerCount<N extends keyof E>(event: N): number {
    return this.listeners.get(event)?.size ?? 0;
  }
}

export class Child {
  constructor(public pid: number) {}
  async write(data: string | Uint8Array | number[]): Promise<void> {
    const text = typeof data === "string" ? data : new TextDecoder().decode(new Uint8Array(data));
    await proc.write({ handle: this.pid, data: text });
  }
  async kill(): Promise<void> {
    await proc.kill({ handle: this.pid });
  }
}

export class Command<O extends string | Uint8Array = string> extends EventEmitter<{
  close: { code: number | null; signal: number | null };
  error: string;
}> {
  readonly stdout = new EventEmitter<{ data: O }>();
  readonly stderr = new EventEmitter<{ data: O }>();
  private constructor(private program: string, private args: string[], options?: SpawnOptions) {
    super();
    if (options?.cwd || options?.env) warnOnce(`Command ${program} options`, "cwd and env come from modules.process.commands");
  }
  static create<O extends string | Uint8Array = string>(program: string, args: string | string[] = [], options?: SpawnOptions): Command<O> {
    return new Command<O>(program, typeof args === "string" ? [args] : args, options);
  }
  static sidecar(program: string): never {
    throw unsupported(`Command.sidecar(${program})`, "sidecars are not implemented; declare the program in modules.process.commands");
  }
  async execute(): Promise<ChildProcess<O>> {
    const r = await proc.run({ command: this.program, args: this.args });
    return { code: r.timedOut ? null : r.code, signal: null, stdout: r.stdout as O, stderr: r.stderr as O };
  }
  async spawn(): Promise<Child> {
    const handle = await proc.spawn({ command: this.program, args: this.args });
    const offOut = proc.onOutput((e) => {
      if (e.handle !== handle) return;
      (e.stream === "stdout" ? this.stdout : this.stderr).emit("data", e.data as O);
    });
    const offExit = proc.onExit((e) => {
      if (e.handle !== handle) return;
      offOut();
      offExit();
      this.emit("close", { code: e.code, signal: null });
    });
    return new Child(handle);
  }
}

export async function open(path: string, _openWith?: string): Promise<void> {
  await shell.open({ url: path });
}
