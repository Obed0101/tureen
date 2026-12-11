// Test fixture written for the Tureen migration tests (MIT).
import { invoke } from "@tauri-apps/api/core";
import { listen, emit } from "@tauri-apps/api/event";
import { open } from "@tauri-apps/plugin-dialog";
import { readTextFile } from "@tauri-apps/plugin-fs";

export async function save(title: string, body: string): Promise<number> {
  return invoke<number>("save_note", { title, body });
}

export async function list(): Promise<string[]> {
  return invoke("list_notes", { limit: 10 });
}

export async function pick(): Promise<string> {
  const picked = await open({ multiple: false });
  return readTextFile(String(picked));
}

export async function unknown(): Promise<unknown> {
  return invoke("not_a_command");
}

void listen<number>("notes/listed", (e) => console.log(e.payload));
void emit("ready");
