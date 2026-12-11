// Replaced by `tureen migrate`: the windows of tauri.conf.json, so that
// shims can tell which window a page is in before window.getInfo answers.
// Hidden windows are not in tureen.json: show() opens them with window.create.
export const windows: { label: string; url?: string; title?: string; width?: number; height?: number;
  hidden?: boolean }[] = [{ label: "main", url: "/" }];
