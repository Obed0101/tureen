// @module @tauri-apps/plugin-positioner
// @map moveWindow not-implemented - Window positions are not implemented; logged no-op.
// @map moveWindowConstrained not-implemented - Window positions are not implemented; logged no-op.
// @map handleIconState not-implemented - Tray positions are not reported; logged no-op.
// @map Position mapped - Enum.
import { noop } from "./internal.js";

export enum Position {
  TopLeft = 0,
  TopRight,
  BottomLeft,
  BottomRight,
  TopCenter,
  BottomCenter,
  LeftCenter,
  RightCenter,
  Center,
  TrayLeft,
  TrayBottomLeft,
  TrayRight,
  TrayBottomRight,
  TrayCenter,
  TrayBottomCenter,
}
export const moveWindow = noop("positioner moveWindow");
export const moveWindowConstrained = noop("positioner moveWindowConstrained");
export const handleIconState = noop("positioner handleIconState");
