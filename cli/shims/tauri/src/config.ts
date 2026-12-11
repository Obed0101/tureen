// Replaced by `tureen migrate`: the windows of tauri.conf.json, so that
// shims can tell which window a page is in before window.getInfo answers.
export const windows: { label: string; url?: string }[] = [{ label: "main", url: "/" }];
