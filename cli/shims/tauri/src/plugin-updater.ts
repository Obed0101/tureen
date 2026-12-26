// @module @tauri-apps/plugin-updater
// @map check partial updater:check Returns an Update or null; signed manifests from modules.updater on Linux and macOS, and on Windows with a runtime that links OpenSSL; headers, timeout and target are ignored.
// @map Update partial updater:install install and downloadAndInstall verify the checked manifest; separate download is not supported.
// @map DownloadEvent partial - Started, Progress per verified file and Finished after successful staging.
import { updater } from "@tureen/api";

export type DownloadEvent =
  | { event: "Started"; data: { contentLength?: number } }
  | { event: "Progress"; data: { chunkLength: number } }
  | { event: "Finished" };

export class Update {
  available = true;
  currentVersion = "";
  date?: string;
  rawJson: Record<string, unknown> = {};
  private closed = false;
  private installing = false;
  private readonly manifestId: string;
  private readonly totalBytes: number;
  constructor(public version: string, public body?: string, result?: updater.CheckResult) {
    this.currentVersion = result?.currentVersion ?? "";
    this.manifestId = result?.manifestId ?? "";
    this.totalBytes = result?.totalBytes ?? 0;
    this.rawJson = { ...result };
  }
  async download(_onEvent?: (e: DownloadEvent) => void): Promise<void> {
    throw new Error("Separate download is unsupported; use downloadAndInstall()");
  }
  async install(): Promise<void> {
    await this.downloadAndInstall();
  }
  async downloadAndInstall(onEvent?: (e: DownloadEvent) => void): Promise<void> {
    if (this.closed || !this.available || !this.manifestId) throw new Error("Check for updates again");
    if (this.installing) throw new Error("Update installation already in progress");
    this.installing = true;
    let verified = 0;
    let off: (() => void) | undefined;
    try {
      onEvent?.({ event: "Started", data: { contentLength: this.totalBytes } });
      if (onEvent) off = updater.onProgress((p) => {
        if (p.manifestId !== this.manifestId || p.verifiedBytes <= verified) return;
        const chunkLength = p.verifiedBytes - verified;
        verified = p.verifiedBytes;
        onEvent({ event: "Progress", data: { chunkLength } });
      });
      await updater.installChecked({ manifestId: this.manifestId });
      this.available = false;
    } finally {
      off?.();
      this.installing = false;
    }
    onEvent?.({ event: "Finished" });
  }
  async close(): Promise<void> { this.closed = true; this.available = false; }
}

export async function check(_options?: Record<string, unknown>): Promise<Update | null> {
  const r = await updater.check();
  return r.available ? new Update(r.version, r.notes, r) : null;
}
