// The NeoHtop commands behind the Settings menu item, ported to TypeScript as
// docs/guides/migrating.md#commands and skills/tureen-port-from-tauri say.
// The Rust bodies are in src-tauri/src/desktop.rs and telemetry.rs (NeoHtop,
// MIT). The settings window is hidden in tauri.conf.json, so `tureen migrate`
// declares it in tureen.json with "visible": false and show() calls
// window.show; tureen.json grants window:modify for its label. get_processes,
// the process sampler, is not ported: it needs native code
// (`tureen migrate --stubs`).
import { emit } from "@tauri-apps/api/event";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import type { Handler } from "./internal.js";
import type { OpenSettingsArgs } from "./commands.js";

const PANES = ["general", "appearance", "privacy"];

// desktop::show: the window lives in another page, so the selected pane
// travels in the settings-pane event and in localStorage, which both
// windows share (same origin), instead of the DesktopState mutex.
async function openSettings(args: OpenSettingsArgs): Promise<null> {
  if (args.pane && PANES.includes(args.pane)) {
    localStorage.setItem("settings-pane", args.pane);
    await emit("settings-pane", args.pane);
  }
  const settings = await WebviewWindow.getByLabel("settings");
  if (!settings) throw "Window unavailable";
  await settings.show();
  return null;
}

export const ported: Record<string, Handler> = {
  open_settings: (args) => openSettings(args as unknown as OpenSettingsArgs),
  settings_pane: () => localStorage.getItem("settings-pane") ?? "",
  // telemetry::analytics_configured: no endpoint in a build without one.
  analytics_configured: () => false,
};
