// The Floral Notepaper commands that the main window needs to list, open,
// create and save notes, ported to TypeScript over the fs and path modules as docs/guides/migrating.md#commands
// and skills/tureen-port-from-tauri say. The Rust bodies are in
// src-tauri/src/lib.rs and src-tauri/src/services/notes.rs (Floral
// Notepaper, MIT). Notes keep the Rust layout: <app data>/metadata.json and
// <app data>/notes/<file>.md. Categories, images and settings are not ported.
import { fs, path } from "@tureen/api";
import type { Handler } from "./internal.js";
import type { NotesCreateArgs, NotesGetArgs, NotesUpdateArgs } from "./commands.js";

interface NoteMetadata {
  id: string; title: string; fileName: string; category: string;
  createdAt: string; updatedAt: string; wordCount: number; preview: string;
}

let base: Promise<string> | undefined;
const dataDir = () => (base ??= path.appDataDir());

async function metadata(): Promise<NoteMetadata[]> {
  const file = `${await dataDir()}/metadata.json`;
  if (!(await fs.exists({ path: file }))) return [];
  return (JSON.parse(await fs.readTextFile({ path: file })) as { notes: NoteMetadata[] }).notes;
}

async function saveMetadata(notes: NoteMetadata[]): Promise<void> {
  await fs.writeTextFile({ path: `${await dataDir()}/metadata.json`, contents: JSON.stringify({ notes }, null, 2) });
}

// services::notes::NoteStore::list_notes: newest first.
async function notesList(): Promise<NoteMetadata[]> {
  return (await metadata()).sort((a, b) => b.updatedAt.localeCompare(a.updatedAt));
}

async function notesGet(args: NotesGetArgs) {
  const meta = (await metadata()).find((n) => n.id === args.id);
  if (!meta) throw { code: "noteNotFound", message: `note ${args.id} not found` };
  const content = await fs.readTextFile({ path: `${await dataDir()}/notes/${meta.fileName}` });
  const { preview: _preview, ...note } = meta;
  return { ...note, content };
}

async function notesCreate(args: NotesCreateArgs) {
  const { title, content, category = "" } = args.request;
  const id = crypto.randomUUID();
  const now = new Date().toISOString();
  const meta: NoteMetadata = {
    id, title, fileName: `${id}.md`, category, createdAt: now, updatedAt: now,
    wordCount: [...content].filter((c) => !/\s/.test(c)).length, preview: content.slice(0, 120),
  };
  await fs.mkdir({ path: `${await dataDir()}/notes`, recursive: true });
  await fs.writeTextFile({ path: `${await dataDir()}/notes/${meta.fileName}`, contents: content });
  await saveMetadata([meta, ...(await metadata())]);
  const { preview: _preview, ...note } = meta;
  return { ...note, content };
}

async function notesUpdate(args: NotesUpdateArgs) {
  const notes = await metadata();
  const meta = notes.find((n) => n.id === args.id);
  if (!meta) throw { code: "noteNotFound", message: `note ${args.id} not found` };
  const { title, content, category = meta.category } = args.request;
  Object.assign(meta, {
    title, category, updatedAt: new Date().toISOString(),
    wordCount: [...content].filter((c) => !/\s/.test(c)).length, preview: content.slice(0, 120),
  });
  await fs.writeTextFile({ path: `${await dataDir()}/notes/${meta.fileName}`, contents: content });
  await saveMetadata(notes);
  const { preview: _preview, ...note } = meta;
  return { ...note, content };
}

export const ported: Record<string, Handler> = {
  app_name: () => "花笺",
  notes_list: () => notesList(),
  notes_get: (args) => notesGet(args as unknown as NotesGetArgs),
  notes_create: (args) => notesCreate(args as unknown as NotesCreateArgs),
  notes_update: (args) => notesUpdate(args as unknown as NotesUpdateArgs),
  categories_list: () => [],
  // NoteStore::default_config (src-tauri/src/services/notes.rs); the other
  // fields are optional and the frontend fills their defaults.
  config_get: async () => ({
    locale: "zh-CN", dataDir: await dataDir(), globalShortcut: "Ctrl+Space", closeToTray: true,
    autostart: false, defaultViewMode: "split", noteAutoSave: true, noteSurfaceAutoSave: true,
  }),
  // The updater is not ported: report the idle state of updater::commands::update_status.
  update_status: () => ({ status: "idle", currentVersion: "1.2.0", channel: "stable" }),
};
