"use strict";

const query = document.querySelector("#search-query");
const matches = document.querySelector("#search-matches");
const statusLine = document.querySelector("#search-status");
const root = new URL(document.body.dataset.root, document.baseURI);
let index;

query.addEventListener("input", async () => {
  const term = query.value.trim().toLowerCase();
  matches.replaceChildren();
  statusLine.textContent = "";
  if (!term) return;
  try {
    index ??= fetch(new URL("search.json", root)).then(response => {
      if (!response.ok) throw new Error("index unavailable");
      return response.json();
    });
    const pages = await index;
    if (query.value.trim().toLowerCase() !== term) return;
    const hits = pages.filter(p => p.text.toLowerCase().includes(term))
      .sort((a, b) => Number(b.title.toLowerCase().includes(term)) - Number(a.title.toLowerCase().includes(term)));
    matches.replaceChildren();
    for (const page of hits) {
      const item = document.createElement("li");
      const link = document.createElement("a");
      link.href = new URL(page.url, root);
      link.textContent = page.title;
      item.append(link);
      matches.append(item);
    }
    statusLine.textContent = hits.length ? hits.length + " matching documents" : "No matching documents";
  } catch {
    index = undefined;
    statusLine.textContent = "Search unavailable. Serve this directory over HTTP or browse Contents.";
  }
});
