"use strict";
// Tureen files: open a folder through the dialog (a session grant for the
// tree), list it, keep the list current with fs.watch, accept dropped files
// and copy paths to the clipboard. Self-test: TUREEN_SELFTEST=1 under
// runtime/ci/gui_session.py.
const T = window.__tureen;
const $ = (id) => document.getElementById(id);
let folder = "";
let watch = 0;
let entries = [];
let dropped = [];

async function list() {
  entries = (await T.invoke("fs.readDir", { path: folder })).sort((a, b) => a.name.localeCompare(b.name));
  const tb = $("rows");
  tb.textContent = "";
  for (const e of entries) {
    const tr = document.createElement("tr");
    const copy = document.createElement("button");
    copy.textContent = "Copy path";
    copy.onclick = () => T.invoke("clipboard.writeText", { text: folder + "/" + e.name });
    for (const v of [e.name, e.type, e.type === "file" ? String(e.size) : ""]) {
      const td = document.createElement("td");
      td.textContent = v;
      tr.append(td);
    }
    const td = document.createElement("td");
    td.append(copy);
    tr.append(td);
    tb.append(tr);
  }
  $("status").textContent = entries.length + " entries";
}
async function openFolder(title = "Open a folder", defaultPath) {
  const picked = await T.invoke("dialog.open", defaultPath ? { title, directory: true, defaultPath } : { title, directory: true });
  if (!picked.length) return "";
  if (watch) await T.invoke("fs.unwatch", { watch }).catch(() => {});
  folder = picked[0];
  $("folder").textContent = folder;
  await list();
  watch = await T.invoke("fs.watch", { path: folder });
  return folder;
}

T.on("fs.change", (p) => {
  if (p.watch === watch) list();
});
T.on("dragdrop.drop", (p) => {
  dropped = p.paths;
  $("status").textContent = p.paths.length + " dropped" + (p.denied ? ", " + p.denied + " outside the allowed folders" : "");
});
$("open").onclick = () => openFolder();
T.invoke("dragdrop.enable").catch(() => {});

async function selftest() {
  const results = [];
  const check = async (name, fn) => {
    try {
      await fn();
      results.push({ name, ok: true });
    } catch (e) {
      results.push({ name, ok: false, error: String((e && e.message) || e) });
    }
  };
  const drive = (d) => T.invoke("test.log", { drive: d });
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const tmp = await T.invoke("path.tempDir");
  const dir = tmp + "/tureen-outside";
  await check("noAccessBeforeTheDialog", async () => {
    try {
      await T.invoke("fs.readDir", { path: dir });
    } catch (e) {
      if (e.code === "E_PERMISSION_DENIED") return;
      throw e;
    }
    throw new Error("listed a folder without a grant");
  });
  await check("openFolderGrantsTree", async () => {
    // The dialog starts in the folder; "Select" with nothing selected picks it.
    await drive({ title: "Open a folder", steps: [{ sleep: 500 }, "alt+s"] });
    const f = await openFolder("Open a folder", dir);
    if (f !== dir) throw new Error("opened " + JSON.stringify(f));
    if (!entries.some((e) => e.name === "picked.txt")) throw new Error(JSON.stringify(entries));
    const grants = await T.invoke("dialog.listGrants");
    if (!grants.some((g) => g.path === dir && g.recursive && g.access === "read")) throw new Error(JSON.stringify(grants));
  });
  await check("copyPath", async () => {
    $("rows").querySelector("button").click();
    for (let i = 0; i < 50; i++) {
      if ((await T.invoke("clipboard.readText")) === dir + "/" + entries[0].name) return;
      await sleep(50);
    }
    throw new Error("clipboard: " + (await T.invoke("clipboard.readText")));
  });
  await check("dropToggles", async () => {
    await T.invoke("dragdrop.disable");
    await T.invoke("dragdrop.enable");
  });
  await check("revokeEndsAccess", async () => {
    const g = (await T.invoke("dialog.listGrants")).find((x) => x.path === dir);
    await T.invoke("dialog.revokeGrant", { id: g.id });
    try {
      await T.invoke("fs.readDir", { path: dir });
    } catch (e) {
      if (e.code === "E_PERMISSION_DENIED") return;
      throw e;
    }
    throw new Error("still listed after revoke");
  });
  const ok = results.every((r) => r.ok);
  await T.invoke("test.report", { app: "files", ok, results });
}

if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
