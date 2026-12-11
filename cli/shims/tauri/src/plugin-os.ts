// @module @tauri-apps/plugin-os
// @map platform partial os:read Synchronous: guessed from the user agent until os.info answers.
// @map type partial os:read Synchronous: guessed from the user agent until os.info answers.
// @map family partial os:read Synchronous: guessed from the user agent until os.info answers.
// @map arch partial os:read Synchronous: x86_64 until os.info answers; x64 and arm64 only.
// @map version partial os:read Synchronous: empty until os.info answers.
// @map locale mapped os:read os.info().locale.
// @map eol partial os:read Synchronous: guessed from the user agent until os.info answers.
// @map exeExtension partial os:read Synchronous: guessed from the user agent until os.info answers.
// @map hostname not-implemented - Resolves to null: the host name is not exposed.
// @map Platform mapped - Type.
// @map Arch mapped - Type.
// @map OsType mapped - Type.
// @map Family mapped - Type.
import { os } from "@tureen/api";
import { quietly } from "./internal.js";

export type Platform = "linux" | "macos" | "ios" | "freebsd" | "dragonfly" | "netbsd" | "openbsd" | "solaris" | "android" | "windows";
export type OsType = "linux" | "windows" | "macos" | "ios" | "android";
export type Family = "unix" | "windows";
export type Arch = "x86" | "x86_64" | "arm" | "aarch64" | "mips" | "mips64" | "powerpc" | "powerpc64" | "riscv64" | "s390x" | "sparc64";

const ua = typeof navigator === "undefined" ? "" : navigator.userAgent;
let plat: OsType = /Windows/.test(ua) ? "windows" : /iPhone|iPad/.test(ua) ? "ios" : /Mac OS X/.test(ua) ? "macos" : /Android/.test(ua) ? "android" : "linux";
let cpu: Arch = /aarch64|arm64/i.test(ua) ? "aarch64" : "x86_64";
let ver = "";
/** Resolves when os.info has answered; await it before reading the synchronous values if they matter. */
export const ready: Promise<void> = quietly(() => os.info()).then((i) => {
  if (!i) return;
  plat = i.platform;
  if (i.arch === "arm64") cpu = "aarch64";
  if (i.arch === "x64") cpu = "x86_64";
  ver = i.version;
});

export const platform = (): Platform => plat;
export const type = (): OsType => plat;
export const family = (): Family => (plat === "windows" ? "windows" : "unix");
export const arch = (): Arch => cpu;
export const version = (): string => ver;
export const eol = (): string => (plat === "windows" ? "\r\n" : "\n");
export const exeExtension = (): string => (plat === "windows" ? "exe" : "");

export async function locale(): Promise<string | null> {
  return (await os.info()).locale || null;
}

export async function hostname(): Promise<string | null> {
  return null;
}
