// Stands in for @tauri-apps/api/webviewWindow. Tureen 0.6 has no window
// show/hide, minimize, maximize, fullscreen, drag or always-on-top
// operations; those calls are logged no-ops (see the benchmark report).
import { window as win } from '@tureen/api';
import { label as current, write } from './backend';

const noop = (what: string) => async () => { write('debug', `[port] window ${what} is not implemented`); };

export class WebviewWindow {
  constructor(public label: string, options: { url?: string; title?: string; width?: number; height?: number } = {}) {
    if (options.url === undefined) return;
    const url = options.url.replace(/\/?$/, '/');
    win.create({ label, url, title: options.title, width: options.width, height: options.height })
      .catch((e) => write('warn', `[port] cannot open window ${label}: ${e}`));
  }
  static async getByLabel(label: string) {
    const all = await win.list();
    return all.some((w) => w.label === label) ? new WebviewWindow(label) : null;
  }
  async close() { await win.close({ label: this.label }); }
  async setFocus() { await win.focus({ label: this.label }); }
  async show() { await win.focus({ label: this.label }).catch(() => null); }
  hide = noop('hide');
  minimize = noop('minimize');
  toggleMaximize = noop('maximize');
  setFullscreen = noop('fullscreen');
  isFullscreen = async () => false;
  isMaximized = async () => false;
  startDragging = noop('drag');
  startResizeDragging = noop('resize drag');
  setAlwaysOnTop = noop('always on top');
  // Resize events are not exposed by Tureen 0.6; the listener never fires.
  onResized() { return Promise.resolve(() => {}); }
}

export function getCurrentWebviewWindow() {
  return new WebviewWindow(current);
}
