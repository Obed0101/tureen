// Written by `tureen migrate`: resolves @tauri-apps/* imports, including
// those inside dependencies, to the Tureen shims in this directory.
//   import { withTureenShim } from "./tureen-shim/vite.mjs";
//   export default withTureenShim(defineConfig({ ... }));
import { readdirSync } from "node:fs";
import { fileURLToPath } from "node:url";

const dir = fileURLToPath(new URL(".", import.meta.url));
const file = (name) => fileURLToPath(new URL(`./${name}`, import.meta.url));
const escape = (s) => s.replace(/[.*+?^${}()|[\]\\/]/g, "\\$&");

export const aliases = [
  { find: /^@tauri-apps\/api$/, replacement: file("api.ts") },
  ...readdirSync(dir)
    .filter((f) => f.endsWith(".ts") && f !== "api.ts" && !["internal.ts", "config.ts", "commands.ts"].includes(f))
    .map((f) => {
      const name = f.slice(0, -3);
      const spec = name.startsWith("plugin-") ? `@tauri-apps/${name}` : `@tauri-apps/api/${name}`;
      return { find: new RegExp(`^${escape(spec)}$`), replacement: file(f) };
    }),
  { find: /^@tureen\/api$/, replacement: file("sdk/index.ts") },
];

function apply(config) {
  const c = config ?? {};
  const resolve = c.resolve ?? {};
  const prev = resolve.alias;
  const list = Array.isArray(prev)
    ? prev
    : prev
      ? Object.entries(prev).map(([find, replacement]) => ({ find, replacement }))
      : [];
  const optimizeDeps = c.optimizeDeps ?? {};
  return {
    ...c,
    resolve: { ...resolve, alias: [...aliases, ...list] },
    // Pre-bundled dependencies would keep their own copy of @tauri-apps/*.
    optimizeDeps: { ...optimizeDeps, exclude: [...(optimizeDeps.exclude ?? []), "@tauri-apps/api"] },
  };
}

/** Wraps a Vite config object, promise or function. */
export function withTureenShim(config) {
  if (typeof config === "function") {
    return (env) => {
      const r = config(env);
      return r && typeof r.then === "function" ? r.then(apply) : apply(r);
    };
  }
  if (config && typeof config.then === "function") return config.then(apply);
  return apply(config);
}
