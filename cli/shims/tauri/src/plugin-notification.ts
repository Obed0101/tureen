// @module @tauri-apps/plugin-notification
// @map sendNotification mapped notification:show title and body; icons, sounds, actions and schedules are ignored.
// @map isPermissionGranted mapped notification:show notification.permissionState() === "granted".
// @map requestPermission partial notification:show Returns the current state; the system decides, there is no prompt.
// @map onAction partial - notification.click with the notification id.
// @map registerActionTypes not-implemented - Notification actions are not implemented.
// @map createChannel not-implemented - Notification channels are mobile only.
// @map channels not-implemented - Notification channels are mobile only.
// @map removeChannel not-implemented - Notification channels are mobile only.
// @map pending not-implemented - Scheduled notifications are not implemented.
// @map active not-implemented - Listing notifications is not implemented.
// @map cancel not-implemented - Cancelling notifications is not implemented.
// @map cancelAll not-implemented - Cancelling notifications is not implemented.
// @map removeActive not-implemented - Removing notifications is not implemented.
// @map removeAllActive not-implemented - Removing notifications is not implemented.
// @map onNotificationReceived not-implemented - Delivery events are not implemented.
// @map Options mapped - Type.
// @map Importance mapped - Enum.
// @map Visibility mapped - Enum.
import { notification } from "@tureen/api";
import { notImplemented } from "./internal.js";

export interface Options {
  title: string;
  body?: string;
  [option: string]: unknown;
}
export enum Importance {
  None = 0,
  Min = 1,
  Low = 2,
  Default = 3,
  High = 4,
}
export enum Visibility {
  Secret = -1,
  Private = 0,
  Public = 1,
}

export function sendNotification(options: Options | string): void {
  const o = typeof options === "string" ? { title: options } : options;
  void notification.show({ title: o.title, ...(o.body ? { body: o.body } : {}) }).catch((e) => console.warn("[tureen-shim] sendNotification", e));
}

export async function isPermissionGranted(): Promise<boolean> {
  return (await notification.permissionState()) === "granted";
}

export async function requestPermission(): Promise<"granted" | "denied" | "default"> {
  const state = await notification.permissionState();
  return state === "granted" ? "granted" : state === "denied" ? "denied" : "default";
}

export async function onAction(cb: (n: { id: number }) => void): Promise<{ unregister(): Promise<void> }> {
  const off = notification.onClick((e) => cb({ id: e.id }));
  return { unregister: async () => off() };
}

const missing = (name: string) => () => notImplemented(name);
export const registerActionTypes = missing("registerActionTypes");
export const createChannel = missing("createChannel");
export const channels = missing("channels");
export const removeChannel = missing("removeChannel");
export const pending = missing("pending");
export const active = missing("active");
export const cancel = missing("cancel");
export const cancelAll = missing("cancelAll");
export const removeActive = missing("removeActive");
export const removeAllActive = missing("removeAllActive");
export const onNotificationReceived = missing("onNotificationReceived");
