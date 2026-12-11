// Pomotroid's vite.config.js (MIT, see LICENSE-upstream.txt) with aliases that
// replace the Tauri packages by the Tureen port in src/tureen-shim.
import { defineConfig } from 'vite';
import { sveltekit } from '@sveltejs/kit/vite';
import { paraglideVitePlugin } from '@inlang/paraglide-js';
import { fileURLToPath } from 'node:url';

const shim = (file) => fileURLToPath(new URL(`./src/tureen-shim/${file}`, import.meta.url));

export default defineConfig(async () => ({
  plugins: [
    paraglideVitePlugin({
      project: './project.inlang',
      outdir: './src/paraglide',
      strategy: ['globalVariable', 'baseLocale'],
      emitTsDeclarations: true,
    }),
    sveltekit(),
  ],
  resolve: {
    alias: [
      { find: /^@tauri-apps\/api\/core$/, replacement: shim('core.ts') },
      { find: /^@tauri-apps\/api\/event$/, replacement: shim('event.ts') },
      { find: /^@tauri-apps\/api\/webviewWindow$/, replacement: shim('webviewWindow.ts') },
      { find: /^@tauri-apps\/plugin-log$/, replacement: shim('log.ts') },
      { find: /^@tauri-apps\/plugin-opener$/, replacement: shim('opener.ts') },
      { find: /^@tauri-apps\/plugin-dialog$/, replacement: shim('dialog.ts') },
      { find: /^@tureen\/api$/, replacement: shim('sdk/index.ts') },
    ],
  },
  clearScreen: false,
}));
