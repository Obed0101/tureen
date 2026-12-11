// Stands in for @tauri-apps/api/core in the Tureen port: each Pomotroid
// command name maps to the TypeScript port of its Rust handler.
import { app, path } from '@tureen/api';
import * as b from './backend';

type Args = Record<string, unknown>;
const unsupported = (name: string) => () => {
  b.write('warn', `[port] ${name} is not implemented in the Tureen port`);
  return null;
};

const commands: Record<string, (a: Args) => unknown> = {
  timer_toggle: () => b.timerCommand('timer_toggle'),
  timer_reset: () => b.timerCommand('timer_reset'),
  timer_restart_round: () => b.timerCommand('timer_restart_round'),
  timer_skip: () => b.timerCommand('timer_skip'),
  timer_get_state: () => b.snapshot(),
  settings_get: () => b.getSettings(),
  settings_set: (a) => b.setSetting(String(a.key), String(a.value)),
  settings_reset_defaults: () => b.resetSettings(),
  shortcuts_reload: unsupported('global shortcuts'),
  themes_list: () => b.listThemes(),
  notification_show: (a) => b.showNotification(String(a.title), String(a.body)),
  window_set_visibility: unsupported('window show/hide'),
  audio_get_custom_info: () => b.customAudioInfo(),
  audio_set_custom: (a) => b.setCustomAudio(String(a.cue), String(a.srcPath)),
  audio_clear_custom: (a) => b.clearCustomAudio(String(a.cue)),
  open_log_dir: unsupported('opening the log directory'),
  get_log_dir: () => path.appLogDir(),
  app_version: async () => (await app.getInfo()).version,
  sessions_clear: () => b.clearSessions(),
  stats_get_detailed: () => b.statsDetailed(),
  stats_get_heatmap: () => b.statsHeatmap(),
  accessibility_trusted: () => true,
  tray_supported: () => true,
  check_update: () => null,
  install_update: () => Promise.reject(new Error('the updater is not ported')),
};

export async function invoke<T>(cmd: string, args: Args = {}): Promise<T> {
  const f = commands[cmd];
  if (!f) throw new Error(`unknown command ${cmd}`);
  await b.init();
  return (await f(args)) as T;
}
