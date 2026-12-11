// Stands in for @tauri-apps/plugin-log.
import { write } from './backend';

export const trace = (m: string) => write('trace', m).then(() => {});
export const debug = (m: string) => write('debug', m).then(() => {});
export const info = (m: string) => write('info', m).then(() => {});
export const warn = (m: string) => write('warn', m).then(() => {});
export const error = (m: string) => write('error', m).then(() => {});
