// Pomotroid commands that the first screen needs, ported to TypeScript as
// docs/guides/migrating.md#commands and skills/tureen-port-from-tauri say.
// The Rust bodies are in src-tauri/src/commands.rs (Pomotroid, MIT). The
// timer runs in the page and emits the events the Rust engine emitted.
// Settings stay in memory; persisting them needs the store module.
import { emit } from "@tauri-apps/api/event";
import type { Handler } from "./internal.js";
import type { SettingsGetArgs, ThemesListArgs, TimerGetStateArgs, TimerResetArgs, TimerToggleArgs } from "./commands.js";

// settings::defaults::DEFAULTS, converted as settings::load does.
const settings = {
  always_on_top: false, break_always_on_top: false, auto_start_work: true, auto_start_break: true,
  tray_icon_enabled: false, min_to_tray: false, min_to_tray_on_close: false, notifications_enabled: false,
  long_break_interval: 4, short_breaks_enabled: true, long_breaks_enabled: true, dial_countdown: true,
  theme_mode: "auto", theme_light: "Pomotroid Light", theme_dark: "Pomotroid",
  tick_sounds_during_work: false, tick_sounds_during_break: false,
  time_work_secs: 1500, time_short_break_secs: 300, time_long_break_secs: 900, volume: 1,
  shortcut_toggle: "Control+F1", shortcut_reset: "Control+F2", shortcut_skip: "Control+F3", shortcut_restart: "Control+F4",
  websocket_enabled: false, websocket_port: 1314, language: "auto", verbose_logging: false, check_for_updates: true,
  global_shortcuts_enabled: false, local_shortcut_toggle: " ", local_shortcut_reset: "ArrowLeft",
  local_shortcut_skip: "ArrowRight", local_shortcut_volume_down: "ArrowDown", local_shortcut_volume_up: "ArrowUp",
  local_shortcut_mute: "m", local_shortcut_fullscreen: "F11",
};

// themes::load_bundled: the same JSON files, bundled by Vite instead of include_str!.
const bundled = import.meta.glob("../static/themes/*.json", { eager: true, import: "default" }) as Record<
  string,
  { name: string; colors: Record<string, string> }
>;

// timer::TimerController, without rounds: enough for play, pause and reset.
const timer = { elapsed_secs: 0, is_running: false, is_paused: false };
let interval: ReturnType<typeof setInterval> | undefined;
const snapshot = () => ({
  round_type: "work", previous_round_type: "work", elapsed_secs: timer.elapsed_secs,
  total_secs: settings.time_work_secs, is_running: timer.is_running, is_paused: timer.is_paused,
  work_round_number: 1, work_rounds_total: settings.long_break_interval, session_work_count: 0,
});

export const ported: Record<string, Handler> = {
  settings_get: (_args: SettingsGetArgs) => ({ ...settings }),
  themes_list: (_args: ThemesListArgs) => Object.values(bundled).map((t) => ({ ...t, is_custom: false })),
  timer_get_state: (_args: TimerGetStateArgs) => snapshot(),
  timer_toggle: async (_args: TimerToggleArgs) => {
    if (timer.is_running) {
      clearInterval(interval);
      Object.assign(timer, { is_running: false, is_paused: true });
      await emit("timer:paused", { elapsed_secs: timer.elapsed_secs });
      return null;
    }
    Object.assign(timer, { is_running: true, is_paused: false });
    await emit(timer.elapsed_secs ? "timer:resumed" : "timer:started",
      timer.elapsed_secs ? { elapsed_secs: timer.elapsed_secs } : { total_secs: settings.time_work_secs });
    interval = setInterval(() => {
      timer.elapsed_secs += 1;
      void emit("timer:tick", { elapsed_secs: timer.elapsed_secs, total_secs: settings.time_work_secs });
    }, 1000);
    return null;
  },
  timer_reset: async (_args: TimerResetArgs) => {
    clearInterval(interval);
    Object.assign(timer, { elapsed_secs: 0, is_running: false, is_paused: false });
    await emit("timer:reset", snapshot());
    return null;
  },
};
