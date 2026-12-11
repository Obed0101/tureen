// Stands in for @tauri-apps/api/event in the Tureen port.
import { listen as tureenListen } from '@tureen/api';
import { emit as tureenEmit, init } from './backend';

export type UnlistenFn = () => void;
export interface Event<T> { event: string; id: number; payload: T }

export async function listen<T>(name: string, handler: (e: Event<T>) => void): Promise<UnlistenFn> {
  await init();
  return tureenListen<T>(name, (payload) => handler({ event: name, id: 0, payload }));
}

export async function emit(name: string, payload?: unknown): Promise<void> {
  await tureenEmit(name, payload ?? null);
}
