// @module @tauri-apps/plugin-clipboard-manager
// @map readText mapped clipboard:read Same call.
// @map writeText mapped clipboard:write Same call; the label option is ignored.
// @map readImage partial clipboard:read Returns an object with rgba() and size() decoded from PNG in the page.
// @map writeImage partial clipboard:write Takes PNG bytes, a URL or RGBA with a size; encoded to PNG in the page.
// @map writeHtml mapped clipboard:write Same call.
// @map clear not-implemented - Clearing the clipboard is not implemented; write an empty string instead.
import { clipboard } from "@tureen/api";
import { notImplemented } from "./internal.js";

export async function readText(): Promise<string> {
  return clipboard.readText();
}

export async function writeText(text: string, _opts?: { label?: string }): Promise<void> {
  await clipboard.writeText({ text });
}

export async function writeHtml(html: string, altText?: string): Promise<void> {
  await clipboard.writeHtml({ html, ...(altText !== undefined ? { text: altText } : {}) });
}

async function decode(png: Uint8Array): Promise<{ rgba: Uint8Array; width: number; height: number }> {
  const bitmap = await createImageBitmap(new Blob([png as BlobPart], { type: "image/png" }));
  const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
  const ctx = canvas.getContext("2d")!;
  ctx.drawImage(bitmap, 0, 0);
  const data = ctx.getImageData(0, 0, bitmap.width, bitmap.height).data;
  return { rgba: new Uint8Array(data.buffer.slice(0)), width: bitmap.width, height: bitmap.height };
}

export async function readImage() {
  const png = (await clipboard.readImage()) as Uint8Array;
  const img = await decode(png);
  return {
    rgba: async () => img.rgba,
    size: async () => ({ width: img.width, height: img.height }),
    png: async () => png,
    close: async () => undefined,
  };
}

type ImageInput = Uint8Array | ArrayBuffer | number[] | string | { rgba(): Promise<Uint8Array>; size(): Promise<{ width: number; height: number }> };

async function toPng(image: ImageInput): Promise<Uint8Array> {
  if (image instanceof Uint8Array) return image;
  if (image instanceof ArrayBuffer) return new Uint8Array(image);
  if (Array.isArray(image)) return new Uint8Array(image);
  if (typeof image === "string") return new Uint8Array(await (await fetch(image)).arrayBuffer());
  const { width, height } = await image.size();
  const canvas = new OffscreenCanvas(width, height);
  canvas.getContext("2d")!.putImageData(new ImageData(new Uint8ClampedArray(await image.rgba()), width, height), 0, 0);
  return new Uint8Array(await (await canvas.convertToBlob({ type: "image/png" })).arrayBuffer());
}

export async function writeImage(image: ImageInput): Promise<void> {
  await clipboard.writeImage(await toPng(image));
}

export function clear(): Promise<void> {
  return notImplemented("clipboard clear", "write an empty string with writeText(\"\") instead");
}
