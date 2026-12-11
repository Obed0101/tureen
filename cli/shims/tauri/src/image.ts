// @module @tauri-apps/api/image
// @map Image partial - Holds encoded bytes (PNG for tray and clipboard); rgba() and size() decode them in the page.
// @map transformImage partial - Accepts Image, bytes or a URL of a PNG in the page assets.
// @map ImageSize mapped - Type.
import { fs } from "@tureen/api";

export interface ImageSize {
  width: number;
  height: number;
}

export class Image {
  private constructor(private data: Uint8Array) {}
  get rid(): number {
    return 0;
  }
  static async new(rgba: Uint8Array | number[], width: number, height: number): Promise<Image> {
    const canvas = new OffscreenCanvas(width, height);
    canvas.getContext("2d")!.putImageData(new ImageData(new Uint8ClampedArray(rgba), width, height), 0, 0);
    return new Image(new Uint8Array(await (await canvas.convertToBlob({ type: "image/png" })).arrayBuffer()));
  }
  static async fromBytes(bytes: Uint8Array | ArrayBuffer | number[]): Promise<Image> {
    return new Image(bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes));
  }
  static async fromPath(path: string): Promise<Image> {
    return new Image(await fs.readFile({ path }));
  }
  /** Encoded bytes as given (PNG for tray icons and the clipboard). */
  async png(): Promise<Uint8Array> {
    return this.data;
  }
  private async decode(): Promise<{ rgba: Uint8Array } & ImageSize> {
    const bitmap = await createImageBitmap(new Blob([this.data as BlobPart]));
    const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
    const ctx = canvas.getContext("2d")!;
    ctx.drawImage(bitmap, 0, 0);
    const rgba = new Uint8Array(ctx.getImageData(0, 0, bitmap.width, bitmap.height).data.buffer.slice(0));
    return { rgba, width: bitmap.width, height: bitmap.height };
  }
  async rgba(): Promise<Uint8Array> {
    return (await this.decode()).rgba;
  }
  async size(): Promise<ImageSize> {
    const d = await this.decode();
    return { width: d.width, height: d.height };
  }
  async close(): Promise<void> {}
}

export function transformImage<T>(image: string | Image | Uint8Array | ArrayBuffer | number[] | null): T {
  return image as T;
}
