// Written by `tureen migrate`: adapts built pages to the Tureen asset server.
//   node tureen-shim/postbuild.mjs <dist> [--route /path ...]
// 1. Moves inline <script> bodies into files next to each page: the Tureen
//    CSP (security.csp) has script-src 'self' and Tauri's build-time hashes
//    of inline scripts do not exist here.
// 2. Copies index.html to <route>/index.html for each window route: Tureen
//    serves files and adds index.html only to paths that end with "/"; there
//    is no single-page-app fallback.
import { createHash } from "node:crypto";
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";

const args = process.argv.slice(2);
const dist = args[0];
if (!dist || !existsSync(dist) || !statSync(dist).isDirectory()) {
  console.error("usage: node tureen-shim/postbuild.mjs <dist> [--route /path ...]");
  process.exit(2);
}
const routes = [];
for (let i = 1; i < args.length; i++) if (args[i] === "--route" && args[i + 1]) routes.push(args[++i]);

for (const route of routes) {
  const rel = route.replace(/^\/+|\/+$/g, "");
  if (!rel || rel.split("/").includes("..")) continue;
  const target = join(dist, rel, "index.html");
  if (existsSync(target)) continue;
  const flat = join(dist, `${rel}.html`);
  mkdirSync(dirname(target), { recursive: true });
  copyFileSync(existsSync(flat) ? flat : join(dist, "index.html"), target);
  console.log(`tureen-shim: ${target} for window route ${route}`);
}

const SCRIPT = /<script(\s[^>]*)?>([\s\S]*?)<\/script\b[^>]*>/gi;
const DATA = /\stype\s*=\s*["']?(application\/(ld\+)?json|importmap|text\/template|text\/x-template)/i;
let moved = 0;
function walk(dir) {
  for (const name of readdirSync(dir)) {
    const path = join(dir, name);
    if (statSync(path).isDirectory()) walk(path);
    else if (name.endsWith(".html")) externalize(path);
  }
}
function externalize(file) {
  const html = readFileSync(file, "utf8").replace(SCRIPT, (whole, attrs = "", body) => {
    if (/\ssrc\s*=/i.test(attrs) || DATA.test(attrs) || !body.trim()) return whole;
    const name = `tureen-inline-${createHash("sha256").update(body).digest("hex").slice(0, 16)}.js`;
    writeFileSync(join(dirname(file), name), body);
    moved++;
    return `<script${attrs} src="./${name}"></script>`;
  });
  writeFileSync(file, html);
}
walk(dist);
console.log(`tureen-shim: moved ${moved} inline script(s) into files under ${dist}`);
