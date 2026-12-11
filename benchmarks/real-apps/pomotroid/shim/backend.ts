// Port of Pomotroid's Rust backend (src-tauri/src at the pinned commit) to
// TypeScript over @tureen/api. Derived from Pomotroid, MIT License,
// Copyright (c) 2018 Christopher Murphy; see ../LICENSE-upstream.txt.
//
// The timer engine runs only in the main window. Other windows forward timer
// commands to it with an event. Settings and sessions live in the Tureen
// store instead of SQLite. Parity gaps are listed in the benchmark report.
import { app, event, fs, listen, log, notification, path, store, tray } from '@tureen/api';

export type RoundType = 'work' | 'short-break' | 'long-break';
const STORE = 'pomotroid';

export const label = (() => {
  const p = location.pathname.replace(/\/+$/, '');
  if (p.endsWith('/settings')) return 'settings';
  if (p.endsWith('/stats')) return 'stats';
  return 'main';
})();
export const isMain = label === 'main';

export function emit(name: string, payload: unknown = null) {
  return event.emit({ name, payload });
}

export function write(level: 'trace' | 'debug' | 'info' | 'warn' | 'error', message: string) {
  return log.write({ level, message }).catch(() => null);
}

// ---------------------------------------------------------------- settings

const DEFAULTS: Record<string, string> = {
  shortcut_toggle: 'Control+F1', shortcut_reset: 'Control+F2',
  shortcut_skip: 'Control+F3', shortcut_restart: 'Control+F4',
  always_on_top: 'false', break_always_on_top: 'false', auto_start_work: 'true',
  auto_start_break: 'true', tray_icon_enabled: 'false', min_to_tray: 'false',
  min_to_tray_on_close: 'false', notifications: 'false', work_rounds: '4',
  dial_countdown: 'true', theme_mode: 'auto', theme_light: 'Pomotroid Light',
  theme_dark: 'Pomotroid', tick_sounds_work: 'false', tick_sounds_break: 'false',
  time_work_secs: '1500', time_short_break_secs: '300', time_long_break_secs: '900',
  volume: '100', websocket_enabled: 'false', websocket_port: '1314', language: 'auto',
  verbose_logging: 'false', check_for_updates: 'true', global_shortcuts_enabled: 'false',
  short_breaks_enabled: 'true', long_breaks_enabled: 'true', local_shortcut_toggle: ' ',
  local_shortcut_reset: 'ArrowLeft', local_shortcut_skip: 'ArrowRight',
  local_shortcut_volume_down: 'ArrowDown', local_shortcut_volume_up: 'ArrowUp',
  local_shortcut_mute: 'm', local_shortcut_fullscreen: 'F11',
};

export type Settings = ReturnType<typeof parseSettings>;
type Map = Record<string, string>;

async function loadMap(): Promise<Map> {
  const v = await store.get({ key: 'settings', store: STORE });
  return v && typeof v === 'object' ? (v as Map) : {};
}
const saveMap = (m: Map) => store.set({ key: 'settings', value: m, store: STORE });

async function seedDefaults(): Promise<Map> {
  const m = await loadMap();
  let changed = false;
  for (const [k, v] of Object.entries(DEFAULTS)) if (!(k in m)) { m[k] = v; changed = true; }
  if (changed) await saveMap(m);
  return m;
}

function parseSettings(m: Map) {
  const b = (k: string) => (m[k] ?? DEFAULTS[k]) === 'true';
  const n = (k: string) => { const v = parseInt(m[k] ?? DEFAULTS[k], 10); return Number.isFinite(v) && v >= 0 ? v : parseInt(DEFAULTS[k], 10); };
  const s = (k: string) => m[k] ?? DEFAULTS[k];
  return {
    always_on_top: b('always_on_top'), break_always_on_top: b('break_always_on_top'),
    auto_start_work: b('auto_start_work'), auto_start_break: b('auto_start_break'),
    tray_icon_enabled: b('tray_icon_enabled'), min_to_tray: b('min_to_tray'),
    min_to_tray_on_close: b('min_to_tray_on_close'), notifications_enabled: b('notifications'),
    long_break_interval: n('work_rounds'), short_breaks_enabled: b('short_breaks_enabled'),
    long_breaks_enabled: b('long_breaks_enabled'), dial_countdown: b('dial_countdown'),
    theme_mode: s('theme_mode'), theme_light: s('theme_light'), theme_dark: s('theme_dark'),
    tick_sounds_during_work: b('tick_sounds_work'), tick_sounds_during_break: b('tick_sounds_break'),
    time_work_secs: n('time_work_secs'), time_short_break_secs: n('time_short_break_secs'),
    time_long_break_secs: n('time_long_break_secs'),
    volume: Math.min(1, Math.max(0, n('volume') / 100)),
    shortcut_toggle: s('shortcut_toggle'), shortcut_reset: s('shortcut_reset'),
    shortcut_skip: s('shortcut_skip'), shortcut_restart: s('shortcut_restart'),
    websocket_enabled: b('websocket_enabled'), websocket_port: n('websocket_port'),
    language: s('language'), verbose_logging: b('verbose_logging'),
    check_for_updates: b('check_for_updates'), global_shortcuts_enabled: b('global_shortcuts_enabled'),
    local_shortcut_toggle: s('local_shortcut_toggle'), local_shortcut_reset: s('local_shortcut_reset'),
    local_shortcut_skip: s('local_shortcut_skip'), local_shortcut_volume_down: s('local_shortcut_volume_down'),
    local_shortcut_volume_up: s('local_shortcut_volume_up'), local_shortcut_mute: s('local_shortcut_mute'),
    local_shortcut_fullscreen: s('local_shortcut_fullscreen'),
    window_x: null, window_y: null, window_width: null, window_height: null,
  };
}

export const getSettings = async () => parseSettings(await seedDefaults());

export async function setSetting(key: string, value: string) {
  const m = await seedDefaults();
  m[key] = value;
  if (key === 'tray_icon_enabled' && value === 'false') {
    m.min_to_tray = 'false';
    m.min_to_tray_on_close = 'false';
  }
  await saveMap(m);
  const s = parseSettings(m);
  await emit('settings:changed', s);
  return s;
}

export async function resetSettings() {
  await saveMap({});
  const s = await getSettings();
  const dir = await audioDir();
  for (const stem of Object.values(STEMS)) await removeStem(dir, stem);
  await emit('settings:changed', s);
  return s;
}

// ---------------------------------------------------------------- sessions and stats

interface Session { id: number; started_at: number; ended_at: number | null; round_type: string; duration_secs: number; completed: boolean }

async function sessions(): Promise<Session[]> {
  const v = await store.get({ key: 'sessions', store: STORE });
  return Array.isArray(v) ? (v as Session[]) : [];
}
const saveSessions = (list: Session[]) => store.set({ key: 'sessions', value: list, store: STORE });
const unixNow = () => Math.floor(Date.now() / 1000);

async function insertSession(round_type: string, duration_secs: number) {
  const list = await sessions();
  const id = (list.length ? list[list.length - 1].id : 0) + 1;
  list.push({ id, started_at: unixNow(), ended_at: null, round_type, duration_secs, completed: false });
  await saveSessions(list);
  return id;
}

async function completeSession(id: number, completed: boolean) {
  const list = await sessions();
  const row = list.find((s) => s.id === id);
  if (row) { row.ended_at = unixNow(); row.completed = completed; await saveSessions(list); }
}

export async function clearSessions() {
  await saveSessions([]);
  await emit('sessions:cleared');
}

const localDate = (unix: number) => {
  const d = new Date(unix * 1000);
  return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, '0')}-${String(d.getDate()).padStart(2, '0')}`;
};

function dayNum(s: string) {
  let [y, m, d] = s.split('-').map(Number);
  if (m <= 2) { y -= 1; m += 12; }
  return y * 365 + Math.floor(y / 4) - Math.floor(y / 100) + Math.floor(y / 400) + Math.floor((153 * m - 457) / 5) + d;
}

function streak(days: string[], today: string) {
  const nums = days.map(dayNum);
  if (!nums.length) return { current: 0, longest: 0 };
  const t = dayNum(today);
  const last = nums[nums.length - 1];
  let current = 0;
  if (last === t || last === t - 1) {
    let expected = last;
    for (let i = nums.length - 1; i >= 0 && nums[i] === expected; i--, expected--) current++;
  }
  let longest = 1, run = 1;
  for (let i = 1; i < nums.length; i++) {
    run = nums[i] === nums[i - 1] + 1 ? run + 1 : 1;
    longest = Math.max(longest, run);
  }
  return { current, longest };
}

function completedWorkByDay(list: Session[]) {
  const byDay = new Map<string, number>();
  for (const s of list) if (s.round_type === 'work' && s.completed) {
    const d = localDate(s.started_at);
    byDay.set(d, (byDay.get(d) ?? 0) + 1);
  }
  return [...byDay.entries()].sort(([a], [b]) => a.localeCompare(b));
}

export async function statsDetailed() {
  const list = await sessions();
  const today = localDate(unixNow());
  const work = list.filter((s) => s.round_type === 'work' && localDate(s.started_at) === today);
  const done = work.filter((s) => s.completed);
  const by_hour = new Array(24).fill(0);
  for (const s of done) by_hour[new Date(s.started_at * 1000).getHours()]++;
  const focus = done.reduce((a, s) => a + s.duration_secs, 0);
  const days = completedWorkByDay(list);
  const weekStart = localDate(unixNow() - 6 * 86400);
  return {
    today: { rounds: done.length, focus_mins: Math.floor((focus + 30) / 60),
      completion_rate: work.length ? done.length / work.length : null, by_hour },
    week: days.filter(([d]) => d >= weekStart).map(([date, rounds]) => ({ date, rounds })),
    streak: streak(days.map(([d]) => d), today),
  };
}

export async function statsHeatmap() {
  const list = await sessions();
  const days = completedWorkByDay(list);
  const done = list.filter((s) => s.round_type === 'work' && s.completed);
  return {
    entries: days.map(([date, count]) => ({ date, count })),
    total_rounds: done.length,
    total_hours: Math.floor(done.reduce((a, s) => a + s.duration_secs, 0) / 3600),
    longest_streak: streak(days.map(([d]) => d), localDate(unixNow())).longest,
  };
}

// ---------------------------------------------------------------- themes

interface Theme { name: string; colors: Record<string, string>; is_custom: boolean }
const bundled = import.meta.glob('../../static/themes/*.json', { eager: true, import: 'default' });

function parseTheme(v: unknown, is_custom: boolean): Theme | null {
  if (!v || typeof v !== 'object') return null;
  const o = v as { name?: unknown; colors?: unknown };
  if (typeof o.name !== 'string' || !o.colors || typeof o.colors !== 'object') return null;
  const colors: Record<string, string> = {};
  for (const [k, c] of Object.entries(o.colors as Record<string, unknown>)) if (typeof c === 'string') colors[k] = c;
  return { name: o.name, colors, is_custom };
}

const themesDir = async () => (await path.appDataDir()) + '/themes';

export async function listThemes(): Promise<Theme[]> {
  const themes = Object.values(bundled).map((v) => parseTheme(v, false)).filter((t): t is Theme => !!t);
  let entries: { name: string; type: string }[] = [];
  try { entries = await fs.readDir({ path: await themesDir() }); } catch { /* no custom themes */ }
  for (const e of entries) {
    if (e.type !== 'file' || !e.name.endsWith('.json')) continue;
    try {
      const t = parseTheme(JSON.parse(await fs.readTextFile({ path: (await themesDir()) + '/' + e.name })), true);
      if (!t) continue;
      const i = themes.findIndex((x) => x.name === t.name);
      if (i >= 0) themes[i] = t; else themes.push(t);
    } catch (err) { write('warn', `[themes] cannot read ${e.name}: ${err}`); }
  }
  return themes;
}

async function watchThemes() {
  const dir = await themesDir();
  try {
    await fs.mkdir({ path: dir, recursive: true });
    await fs.watch({ path: dir });
    let timer: ReturnType<typeof setTimeout> | undefined;
    fs.onChange(() => {
      clearTimeout(timer);
      timer = setTimeout(async () => emit('themes:changed', await listThemes()), 300);
    });
  } catch (err) { write('warn', `[themes] watcher unavailable: ${err}`); }
}

// ---------------------------------------------------------------- audio

const STEMS: Record<string, string> = {
  work_alert: 'custom_work_alert', short_break_alert: 'custom_short_break_alert',
  long_break_alert: 'custom_long_break_alert',
};
const NAME_KEYS: Record<string, string> = {
  work_alert: 'custom_work_alert_name', short_break_alert: 'custom_short_break_alert_name',
  long_break_alert: 'custom_long_break_alert_name',
};
const BUILTIN: Record<string, string> = {
  work_alert: '/audio/alert-work.mp3', short_break_alert: '/audio/alert-short-break.mp3',
  long_break_alert: '/audio/alert-long-break.mp3', tick: '/audio/tick.mp3',
};
const audioDir = async () => (await path.appDataDir()) + '/audio';
const customUrls: Record<string, string> = {};

async function removeStem(dir: string, stem: string) {
  try {
    for (const e of await fs.readDir({ path: dir }))
      if (e.name.replace(/\.[^.]*$/, '') === stem) await fs.remove({ path: dir + '/' + e.name });
  } catch { /* directory missing */ }
}

async function loadCustom(cue: string): Promise<string | null> {
  const dir = await audioDir();
  try {
    for (const e of await fs.readDir({ path: dir }))
      if (e.name.replace(/\.[^.]*$/, '') === STEMS[cue]) {
        const bytes = await fs.readFile({ path: dir + '/' + e.name });
        if (customUrls[cue]) URL.revokeObjectURL(customUrls[cue]);
        customUrls[cue] = URL.createObjectURL(new Blob([bytes as BlobPart]));
        return e.name;
      }
  } catch { /* none */ }
  delete customUrls[cue];
  return null;
}

function play(cue: string, volume: number) {
  const a = new Audio(customUrls[cue] ?? BUILTIN[cue]);
  a.volume = volume;
  a.play().catch((e) => write('warn', `[audio] ${cue}: ${e}`));
}

export async function setCustomAudio(cue: string, srcPath: string) {
  if (!STEMS[cue]) throw new Error(`unknown audio cue: '${cue}'`);
  const dir = await audioDir();
  await fs.mkdir({ path: dir, recursive: true });
  await removeStem(dir, STEMS[cue]);
  const ext = /\.([^./]+)$/.exec(srcPath)?.[1] ?? 'mp3';
  await fs.copyFile({ from: srcPath, to: `${dir}/${STEMS[cue]}.${ext}` });
  const display = srcPath.split('/').pop() || 'custom';
  const m = await seedDefaults();
  m[NAME_KEYS[cue]] = display;
  await saveMap(m);
  await emit('port:audio-changed', cue);
  return display;
}

export async function clearCustomAudio(cue: string) {
  if (!STEMS[cue]) throw new Error(`unknown audio cue: '${cue}'`);
  await removeStem(await audioDir(), STEMS[cue]);
  const m = await seedDefaults();
  delete m[NAME_KEYS[cue]];
  await saveMap(m);
  await emit('port:audio-changed', cue);
}

export async function customAudioInfo() {
  const m = await loadMap();
  const out: Record<string, string | null> = {};
  for (const cue of Object.keys(STEMS)) {
    const file = await loadCustom(cue);
    out[cue] = file ? (m[NAME_KEYS[cue]] ?? file) : null;
  }
  return out;
}

// ---------------------------------------------------------------- tray

let trayOn = false;
let trayColors: Record<string, string> = {};
let trayMenu = { running: false, paused: false };
let lastProgress = -1;

async function renderIcon(round: string, paused: boolean, progress: number, countdown: boolean) {
  const size = 64, c = size / 2, r = c - 5;
  const canvas = new OffscreenCanvas(size, size);
  const g = canvas.getContext('2d')!;
  const color = round === 'work' ? trayColors['--color-focus-round'] ?? '#ff4e4d'
    : round === 'short-break' ? trayColors['--color-short-round'] ?? '#05ec8c' : trayColors['--color-long-round'] ?? '#0bbddb';
  g.lineWidth = 6;
  g.strokeStyle = 'rgba(255,255,255,0.65)';
  g.beginPath(); g.arc(c, c, r, 0, 2 * Math.PI); g.stroke();
  const p = countdown ? 1 - progress : progress;
  g.strokeStyle = paused ? trayColors['--color-foreground'] ?? '#ffffff' : color;
  g.beginPath(); g.arc(c, c, r, -Math.PI / 2, -Math.PI / 2 + 2 * Math.PI * p); g.stroke();
  return canvas.convertToBlob({ type: 'image/png' });
}

async function updateTray(round: string, paused: boolean, progress: number) {
  if (!trayOn) return;
  const s = await getSettings();
  const label = trayMenu.running ? 'Pause' : trayMenu.paused ? 'Resume' : 'Start';
  const enabled = trayMenu.running || trayMenu.paused;
  await tray.set({
    tooltip: 'Pomotroid',
    items: [
      { id: 'toggle', label }, { id: 'skip', label: 'Skip', enabled },
      { id: 'reset-round', label: 'Reset Round', enabled }, { label: '-' },
      { id: 'show', label: 'Show' }, { id: 'exit', label: 'Exit' },
    ],
  }, await renderIcon(round, paused, progress, s.dial_countdown)).catch((e) => write('warn', `[tray] ${e}`));
}

async function applyTray(s: Settings) {
  const want = s.tray_icon_enabled || s.min_to_tray;
  const name = s.theme_mode === 'dark' ? s.theme_dark : s.theme_light;
  trayColors = (await listThemes()).find((t) => t.name.toLowerCase() === name.toLowerCase())?.colors ?? {};
  if (want) { trayOn = true; await updateTray(seq.current, !shared.running && shared.elapsed > 0, 0); }
  else if (trayOn) { trayOn = false; await tray.remove().catch(() => null); }
}

// ---------------------------------------------------------------- timer

const seq = { current: 'work' as RoundType, previous: null as RoundType | null, workRound: 1, total: 4, sessionCount: 1 };
const shared = { elapsed: 0, running: false };
let settings: Settings;
let engineTotal = 0;
let ticker: ReturnType<typeof setTimeout> | undefined;
let segment = { start: 0, base: 0, ticks: 0 };
let sessionId: number | null = null;

const duration = (r = seq.current) =>
  r === 'work' ? settings.time_work_secs : r === 'short-break' ? settings.time_short_break_secs : settings.time_long_break_secs;

export const snapshot = () => ({
  round_type: seq.current, previous_round_type: seq.previous ?? '', elapsed_secs: shared.elapsed,
  total_secs: duration(), is_running: shared.running, is_paused: !shared.running && shared.elapsed > 0,
  work_round_number: seq.workRound, work_rounds_total: seq.total, session_work_count: seq.sessionCount,
});

function advance() {
  seq.previous = seq.current;
  if (seq.current === 'work') {
    if (seq.workRound >= seq.total) {
      if (settings.long_breaks_enabled) seq.current = 'long-break';
      else if (settings.short_breaks_enabled) { seq.workRound = 0; seq.current = 'short-break'; }
      else { seq.workRound = 1; seq.current = 'work'; }
    } else if (settings.short_breaks_enabled) seq.current = 'short-break';
    else { seq.workRound++; seq.current = 'work'; }
  } else if (seq.current === 'short-break') { seq.workRound++; seq.current = 'work'; }
  else { seq.workRound = 1; seq.current = 'work'; }
  if (seq.current === 'work') seq.sessionCount++;
}

function schedule() {
  const next = segment.start + 1000 * (segment.ticks + 1);
  ticker = setTimeout(tick, Math.max(0, next - performance.now()));
}

function startRunning(base: number) {
  segment = { start: performance.now(), base, ticks: 0 };
  shared.running = true;
  schedule();
}

function stopRunning() {
  clearTimeout(ticker);
  ticker = undefined;
  shared.running = false;
}

async function tick() {
  segment.ticks++;
  shared.elapsed = segment.base + segment.ticks;
  const total = engineTotal;
  emit('timer:tick', { elapsed_secs: shared.elapsed, total_secs: total });
  if (shared.elapsed === 1 && sessionId === null) sessionId = await insertSession(seq.current, duration());
  if (seq.current === 'work' ? settings.tick_sounds_during_work : settings.tick_sounds_during_break) play('tick', settings.volume);
  const progress = total > 0 ? shared.elapsed / total : 0;
  if (Math.abs(progress - lastProgress) >= 0.01) { lastProgress = progress; updateTray(seq.current, false, progress); }
  if (shared.elapsed >= total) { stopRunning(); shared.elapsed = 0; await complete(false); }
  else schedule();
}

async function complete(skipped: boolean) {
  write('info', `[timer] round complete type=${seq.current} skipped=${skipped}`);
  if (sessionId !== null) { const id = sessionId; sessionId = null; await completeSession(id, !skipped); }
  advance();
  shared.elapsed = 0;
  shared.running = false;
  engineTotal = duration();
  await emit('timer:round-change', snapshot());
  play(seq.current === 'work' ? 'work_alert' : seq.current === 'short-break' ? 'short_break_alert' : 'long_break_alert', settings.volume);
  lastProgress = -1;
  trayMenu = { running: false, paused: false };
  await updateTray(seq.current, false, 0);
  if (seq.current === 'work' ? settings.auto_start_work : settings.auto_start_break) start();
}

function start() {
  shared.elapsed = 0;
  emit('timer:started', { total_secs: engineTotal });
  trayMenu = { running: true, paused: false };
  startRunning(0);
}

async function resetIdle() {
  sessionId = null;
  shared.elapsed = 0;
  shared.running = false;
  engineTotal = duration();
  await emit('timer:reset', snapshot());
  lastProgress = -1;
  trayMenu = { running: false, paused: false };
  await updateTray(seq.current, false, 0);
}

export async function timerCommand(cmd: string) {
  if (!isMain) return void event.emit({ name: 'port:timer', payload: cmd, target: 'main' });
  switch (cmd) {
    case 'timer_toggle':
      if (shared.running) {
        stopRunning();
        emit('timer:paused', { elapsed_secs: shared.elapsed });
        trayMenu = { running: false, paused: true };
        updateTray(seq.current, true, shared.elapsed / engineTotal);
      } else if (shared.elapsed > 0) {
        emit('timer:resumed', { elapsed_secs: shared.elapsed });
        trayMenu = { running: true, paused: false };
        startRunning(shared.elapsed);
      } else start();
      break;
    case 'timer_reset':
      seq.current = 'work'; seq.previous = null; seq.workRound = 1; seq.sessionCount = 1;
      stopRunning();
      await resetIdle();
      break;
    case 'timer_restart_round':
      stopRunning();
      await resetIdle();
      break;
    case 'timer_skip':
      stopRunning();
      shared.elapsed = 0;
      await complete(true);
      break;
  }
}

function applySettings(next: Settings) {
  settings = next;
  seq.total = next.long_break_interval;
  if (!shared.running && shared.elapsed === 0) engineTotal = duration();
}

// ---------------------------------------------------------------- startup

let started: Promise<void> | undefined;

export function init() {
  started ??= (async () => {
    settings = await getSettings();
    if (!isMain) return;
    seq.total = settings.long_break_interval;
    engineTotal = duration();
    for (const cue of Object.keys(STEMS)) await loadCustom(cue);
    listen<string>('port:timer', (cmd) => timerCommand(cmd));
    listen<string>('port:audio-changed', (cue) => loadCustom(cue));
    listen<Settings>('settings:changed', async (s) => {
      applySettings(s);
      await emit('timer:reset', snapshot());
      await applyTray(s);
    });
    tray.onMenu(async ({ id }) => {
      if (id === 'toggle') await timerCommand('timer_toggle');
      else if (id === 'skip') await timerCommand('timer_skip');
      else if (id === 'reset-round') await timerCommand('timer_restart_round');
      else if (id === 'exit') await app.exit();
    });
    await applyTray(settings);
    watchThemes();
    write('info', '[app] Tureen port backend ready');
  })();
  return started;
}

export async function showNotification(title: string, body: string) {
  await notification.show({ title, body }).catch((e) => write('warn', `[notifications] ${e}`));
}
