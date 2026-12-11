// Move the inline scripts of a built HTML page into files next to it.
// Tauri adds hashes of inline scripts to the CSP at build time; Tureen sends
// the CSP from tureen.json unchanged, so SvelteKit's inline bootstrap script
// would be blocked by `default-src 'self'`. Tureen also loads the page as
// /index.html, a path SvelteKit's router does not know, so the moved script
// first rewrites the address to the directory path.
import { createHash } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

const file = process.argv[2];
let count = 0;
const html = readFileSync(file, 'utf8').replace(
  /<script(\s[^>]*)?>([\s\S]*?)<\/script[^>]*>/gi,
  (whole, attrs = '', body) => {
    if (/\ssrc\s*=/i.test(attrs) || !body.trim()) return whole;
    const name = `inline-${createHash('sha256').update(body).digest('hex').slice(0, 16)}.js`;
    const fix = "if (location.pathname.endsWith('/index.html')) " +
      "history.replaceState(history.state, '', location.pathname.slice(0, -10) + location.search + location.hash);\n";
    writeFileSync(join(dirname(file), '_app', name), fix + body);
    count++;
    return `<script${attrs} src="/_app/${name}"></script>`;
  },
);
writeFileSync(file, html);
console.log(`externalized ${count} inline script(s) in ${file}`);
