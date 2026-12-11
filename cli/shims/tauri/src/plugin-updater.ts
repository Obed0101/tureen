// @module @tauri-apps/plugin-updater
// @map check partial updater:check Returns an Update or null; signed manifests from modules.updater (Linux only); headers, timeout and target are ignored.
// @map Update partial updater:install downloadAndInstall and install call updater.install; progress events are not reported.
// @map DownloadEvent partial - Type; only Finished is sent.
import { updater } from "@tureen/api";
import { warnOnce } from "./internal.js";

export type DownloadEvent =
  | { event: "Started"; data: { contentLength?: number } }
  | { event: "Progress"; data: { chunkLength: number } }
  | { event: "Finished" };

export class Update {
  available = true;
  currentVersion = "";
  date?: string;
  rawJson: Record<string, unknown> = {};
  constructor(public version: string, public body?: string) {}
  async download(onEvent?: (e: DownloadEvent) => void): Promise<void> {
    warnOnce("Update.download", "download and install are one step in Tureen; download does nothing");
    onEvent?.({ event: "Finished" });
  }
  async install(): Promise<void> {
    await updater.install();
  }
  async downloadAndInstall(onEvent?: (e: DownloadEvent) => void): Promise<void> {
    await updater.install();
    onEvent?.({ event: "Finished" });
  }
  async close(): Promise<void> {}
}

export async function check(_options?: Record<string, unknown>): Promise<Update | null> {
  const r = await updater.check();
  return r.available ? new Update(r.version, r.notes) : null;
}
