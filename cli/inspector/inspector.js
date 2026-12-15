"use strict";
(() => {
  const token = location.hash.slice(1);
  history.replaceState(null, "", location.pathname);
  const $ = id => document.getElementById(id);
  const names = {sessions:"Sessions & devices", elements:"Elements", console:"Console", ipc:"IPC",
    permissions:"Permissions", updates:"Updates", events:"Events", plugins:"Plugins", storage:"Storage", performance:"Performance"};
  let panel = "sessions", cursor = 0, generation = 0;
  const el = (tag, text) => {
    const n = document.createElement(tag);
    if (text !== undefined) n.textContent = text;
    return n;
  };
  const format = v => v === null ? "Not available" : typeof v === "object" ? JSON.stringify(v) : String(v);
  function table(title, rows) {
    const target = $("output");
    target.append(el("h2", title));
    if (!rows.length) { target.append(el("p", "No matching records.")); return; }
    const cols = [...new Set(rows.flatMap(Object.keys))];
    const wrap = el("div"), t = el("table"), h = t.createTHead().insertRow();
    wrap.className = "scroll";
    for (const col of cols) h.append(el("th", col));
    const body = t.createTBody();
    for (const row of rows) {
      const tr = body.insertRow();
      for (const col of cols) tr.insertCell().textContent = Object.hasOwn(row,col) ? format(row[col]) : "";
    }
    wrap.append(t); target.append(wrap);
  }
  async function load(next = false) {
    const gen = ++generation, since = next ? cursor : 0;
    $("title").textContent = names[panel];
    $("severity").hidden = panel !== "console";
    $("window").disabled = ["sessions","updates"].includes(panel);
    $("next").hidden = true;
    $("output").replaceChildren();
    for (const b of document.querySelectorAll("nav button"))
      if (b.dataset.panel === panel) b.setAttribute("aria-current","page"); else b.removeAttribute("aria-current");
    if (!token) { $("status").textContent = "Open the private URL printed by tureen inspect."; return; }
    $("status").textContent = "Reading…";
    try {
      const q = new URLSearchParams({since});
      if (!$("window").disabled && $("window").value) q.set("window", $("window").value);
      if (panel === "console") q.set("level", $("level").value);
      const r = await fetch("/api/" + panel + "?" + q, {headers:{Authorization:"Bearer " + token}, redirect:"error"});
      if (!r.ok) {
        const error = r.headers.get("Content-Type")?.includes("application/json") ? (await r.json()).message : await r.text();
        throw new Error(error || "Request failed");
      }
      const data = await r.json();
      if (gen !== generation) return;
      if (data.windows) {
        const selected = $("window").value;
        $("window").replaceChildren(new Option("Default / all",""), ...data.windows.map(w => new Option(w.label,w.label)));
        if (data.windows.some(w => w.label === selected)) $("window").value = selected;
        table("Session", [{device:data.device, session:data.session, app:data.app, connected:data.connected}]);
        table("Windows", data.windows);
      } else if (data.nodes) table("DOM and accessibility roles", data.nodes);
      else if (data.entries) {
        if (data.capabilities) table("Configured and session grants", data.capabilities);
        table(panel === "permissions" ? "Decisions" : "Records", data.entries);
        cursor = data.cursor;
        $("next").hidden = false;
      } else table("Measurements", Object.entries(data).map(([metric,value]) => ({metric,value})));
      $("status").textContent = "Read from local device" + (data.dropped ? " · " + data.dropped + " older records dropped" : "")
        + (data.truncated ? " · tree truncated" : "");
    } catch (e) { if (gen === generation) $("status").textContent = "Unavailable: " + e.message; }
  }
  for (const [id,name] of Object.entries(names)) {
    const b = el("button",name); b.dataset.panel = id;
    b.onclick = () => { panel = id; load(); }; document.querySelector("nav").append(b);
  }
  $("refresh").onclick = () => load(); $("next").onclick = () => load(true);
  $("window").onchange = $("level").onchange = () => load();
  load();
})();
