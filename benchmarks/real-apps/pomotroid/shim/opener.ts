// Stands in for @tauri-apps/plugin-opener.
import { shell } from '@tureen/api';

export async function openUrl(url: string) {
  await shell.open({ url });
}
