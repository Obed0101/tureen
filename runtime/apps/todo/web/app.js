"use strict";
// Tureen todo: the list lives in the store module (key "items"); File >
// Export writes it to a file the user picks in a save dialog; File > Clear
// asks for confirmation. Self-test: TUREEN_SELFTEST=1 under
// runtime/ci/gui_session.py, which answers the dialogs.
const T = window.__tureen;
const $ = (id) => document.getElementById(id);
let items = [];

async function load() {
  items = (await T.invoke("store.get", { key: "items" })) || [];
  render();
}
async function save() {
  await T.invoke("store.set", { key: "items", value: items });
  render();
}
function render() {
  const ul = $("list");
  ul.textContent = "";
  items.forEach((it, i) => {
    const li = document.createElement("li");
    li.className = it.done ? "done" : "";
    const box = document.createElement("input");
    box.type = "checkbox";
    box.checked = it.done;
    box.setAttribute("aria-label", "Done: " + it.text);
    box.onchange = () => toggle(i);
    const span = document.createElement("span");
    span.textContent = it.text;
    const del = document.createElement("button");
    del.textContent = "Delete";
    del.onclick = () => remove(i);
    li.append(box, span, del);
    ul.append(li);
  });
  $("status").textContent = items.filter((i) => !i.done).length + " left";
}
async function add(text) {
  items.push({ text, done: false });
  await save();
}
async function toggle(i) {
  items[i].done = !items[i].done;
  await save();
}
async function remove(i) {
  items.splice(i, 1);
  await save();
}
// Returns the path written, or "" if the user cancelled.
async function exportList(title = "Export to-do list") {
  const path = await T.invoke("dialog.save", { title, defaultName: "todo.json", filters: [{ name: "JSON", extensions: ["json"] }] });
  if (!path) return "";
  await T.invoke("fs.writeTextFile", { path, contents: JSON.stringify(items, null, 2) + "\n" });
  await T.invoke("notification.show", { title: "To-do list exported", body: path }).catch(() => {});
  return path;
}
async function clearAll(title = "Clear the list") {
  if (!(await T.invoke("dialog.confirm", { title, message: "Remove every item?", kind: "warning" }))) return false;
  items = [];
  await save();
  return true;
}
async function setupMenu() {
  await T.invoke("menu.setWindowMenu", {
    items: [
      { label: "_File", items: [
        { id: "export", label: "_Export…", accelerator: "Ctrl+E" },
        { id: "clear", label: "_Clear…", accelerator: "Ctrl+Shift+Delete" },
      ] },
    ],
  });
  T.on("menu.click", ({ id }) => {
    if (id === "export") exportList();
    if (id === "clear") clearAll();
  });
}

$("add").onsubmit = async (e) => {
  e.preventDefault();
  const t = $("text").value.trim();
  if (t) await add(t);
  $("text").value = "";
};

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
  const tmp = await T.invoke("path.tempDir").catch(() => "");
  await check("noDevOps", async () => {
    for (const op of ["dev.eval", "dev.call", "ui.snapshot"]) {
      try { await T.invoke(op, {}); }
      catch (e) { if (e.code === "E_UNSUPPORTED") continue; throw e; }
      throw new Error("release accepted " + op);
    }
  });
  await check("storeRoundTrip", async () => {
    await T.invoke("store.clear");
    await load();
    await add("write the docs");
    await add("ship it");
    await toggle(0);
    await load(); // from the store again
    if (items.length !== 2 || !items[0].done || items[1].text !== "ship it") throw new Error(JSON.stringify(items));
    if ($("list").children.length !== 2) throw new Error("not rendered");
  });
  await check("exportThroughSaveDialog", async () => {
    const file = tmp + "/tureen-outside/todo.json";
    await drive({ title: "Export to-do list", steps: ["ctrl+a", { type: file }, "Return"] });
    const path = await exportList();
    if (path !== file) throw new Error("exported to " + path);
  });
  await check("writeOutsideGrantDenied", async () => {
    try {
      await T.invoke("fs.writeTextFile", { path: tmp + "/tureen-outside/other.json", contents: "x" });
    } catch (e) {
      if (e.code === "E_PERMISSION_DENIED") return;
      throw e;
    }
    throw new Error("wrote outside the granted file");
  });
  await check("menuShortcutClears", async () => {
    await setupMenu();
    await drive({ title: "Tureen todo", closes: false, steps: ["ctrl+shift+Delete"] });
    await drive({ title: "Clear the list", steps: ["Return"] });
    for (let i = 0; i < 100 && items.length; i++) await new Promise((r) => setTimeout(r, 100));
    if (items.length !== 0) throw new Error("not cleared");
    if (((await T.invoke("store.get", { key: "items" })) || []).length !== 0) throw new Error("store not cleared");
  });
  const ok = results.every((r) => r.ok);
  await T.invoke("test.report", { app: "todo", ok, results });
}

if (new URLSearchParams(location.search).get("selftest") === "1") selftest();
else load().then(setupMenu);
