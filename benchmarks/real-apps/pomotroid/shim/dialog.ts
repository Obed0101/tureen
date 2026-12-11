// Stands in for @tauri-apps/plugin-dialog.
import { dialog } from '@tureen/api';

export async function open(options: { multiple?: boolean; directory?: boolean; filters?: { name: string; extensions: string[] }[] } = {}) {
  const picked = await dialog.open(options);
  if (options.multiple) return picked.length ? picked : null;
  return picked[0] ?? null;
}
