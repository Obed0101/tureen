import './styles.css';
import { invoke } from "@tauri-apps/api/core";
import { readText } from '@tauri-apps/plugin-clipboard-manager';
import { open } from '@tauri-apps/plugin-dialog';
const sample = "import { invoke } from '@tauri-apps/api/core';";
export const copy = async () => invoke('save_note', { value: await readText() });
