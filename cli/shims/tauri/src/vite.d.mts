// Types for vite.mjs, so that a TypeScript Vite config can import it.
export declare const aliases: { find: RegExp; replacement: string }[];
/** Wraps a Vite config object, promise or function. */
export declare function withTureenShim<T>(config: T): T;
