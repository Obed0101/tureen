# Configure tureen.json

Put the manifest at the project root. The parser accepts JSON with
`//` and `/* ... */` comments, not duplicate keys. This configuration
expects a file at `web/index.html`:

```json
{
  "app": { "id": "com.example.notes", "name": "Notes", "version": "0.1.0" },
  "windows": [{ "label": "main", "title": "Notes" }],
  "frontend": { "root": "web" },
  "capabilities": [{ "id": "info", "windows": ["main"], "permissions": ["app:read"] }]
}
```

| Field | Type and meaning |
|---|---|
| `app.id` | String up to 128 bytes. At least two dot-separated segments; each starts with a letter and contains letters, digits or hyphens. Default: `dev.tureen.app`. |
| `app.name`, `app.version` | Nonempty strings (up to 1024 and 64 bytes). Defaults: `Tureen app`, `0.0.0`. |
| `windows` | Array. Each window requires a unique `label` (1–64 letters, digits, underscores or hyphens). Optional `title` and app-local `url`; URL defaults to `/index.html`. Integer `width` and `height` range from 100 to 16384 and default to 800 and 600. Minimum sizes: `minWidth` and `minHeight` (0–16384, default 0). `visible` (default `true`) opens the window hidden when false. `center` (default `true`) centers the window when there is no saved state geometry; Tauri defaults to `false`. `backgroundColor` is `#RRGGBB` or `#RRGGBBAA`. `titleBarStyle` is `visible` (default), `hidden` or `overlay`; `hiddenTitle` hides the title text; `theme` is `system` (default), `light` or `dark`. `preventOverflow` (default `true`) keeps at least a titlebar strip reachable when a move takes the window off-screen; it does not force a screen-sized window back to a fixed origin. `state` (default `false`) persists geometry per label in `$APPDATA/window-state.json`. `trafficLightPosition` is a macOS-only object `{ "x": 0–1024, "y": 0–1024 }` that positions the three window buttons for a custom title bar: x moves the group's left edge, y sets the title-bar container height to `close.height + y`, and the buttons keep their native y in that container, so their visible offset from the window top grows with y (Tauri's result for the same value); other platforms ignore it. macOS implements all of these; GTK and Windows support minimum size, background, centering, position and maximize, and return `E_UNSUPPORTED` for `hidden`/`overlay` title bars, `hiddenTitle` and non-system themes (GTK approximates `theme` with the global dark preference instead). |
| `frontend.root`, `frontend.dist` | Static source directory (default: `.`) and packaged assets directory (default: root). Use project-relative paths without parent segments. |
| `frontend.devServer` | One of `auto` (default), `vite` or `none`. Use `none` for static files. |
| `frontend.devUrl` | URL for a server you run: HTTP on a loopback host with an explicit port. |
| `frontend.buildCommand` | Single-line command executed before packing; unset by default. Review it before building an unfamiliar project. |
| `capabilities` | Array; each entry requires a unique `id` and a nonempty `windows` list. Optional `description`, `origins`, `platforms`, `permissions`, `deny` and `scopes`. See [security](security.md). |
| `security.csp` | Nonempty single-line Content Security Policy string (up to 8192 bytes). |
| `modules` | Settings, not grants: `process.commands`, `deeplink.schemes`, `deeplink.singleInstance`, `updater.endpoint` and `updater.pubkeys`. Each process command has a `program` (a string or an array of 1–16 candidates) and an optional `allowOverride` (default `false`). See [module examples](modules.md). |
| `bundle.externalBin` | Array of at most 256 project-relative executable files. `tureen build` copies each next to the staged executable (`Contents/MacOS` in a macOS app) with mode `0755`. |
| `bundle.resources` | Array of at most 256 project-relative files or directories. The build copies them under `Contents/Resources` on macOS and under the app root on Linux and Windows, keeping the relative path. |
| `bundle.icon`, `bundle.copyright` | A project-relative `.icns` file and a single-line copyright string. The build copies the icon into `Contents/Resources` and writes `CFBundleIconFile` and `NSHumanReadableCopyright`. |
| `bundle.macos` | `minimumSystemVersion` (`LSMinimumSystemVersion`, a dotted version, default `11.0`) and `category` (`LSApplicationCategoryType`, for example `public.app-category.video`). |
| `$schema` | Optional string. |
| `plugins` | Object mapping plugin names to `{ "path": "plugins/<name>", "start": "lazy" \| "eager" }`. Paths stay inside the project; packages are validated and pinned with `tureen plugin lock`. See [native extensions](native-extensions.md). |

Bundle paths are relative to the project, cannot contain `..`, and must name
an existing file or directory when you build. `tureen doctor` reports missing
paths and external binaries without the executable bit.

A process command's `program` is one candidate or an array of 1 to 16. A
candidate is an absolute path, a path under `$EXEDIR`, `$RESOURCE` or
`$APPDATA`, or a bare program name without separators, looked up in `PATH`.
Only those three variables expand for programs. The first existing,
executable regular file wins, so list the bundled executable first and the
bare name last; the same manifest then works in development, where the
staged path is absent. A command with `"allowOverride": true` may be pointed
at a user-picked executable with `process.setProgramOverride` (permission
`process:configure`); the runtime validates an absolute, regular, executable
file, follows symlinks and stores the canonical path in
`$APPDATA/.tureen/program-overrides.json` (directory `0700`, file `0600`).
That directory is runtime-private: the page's `fs` scope cannot read or
write it even when it allows `$APPDATA/**`. Clearing the override with
`process.clearProgramOverride` restores the manifest candidates.

`dialog.open`, `dialog.save` and `dragdrop.enable` can add persistent file
grants. The runtime keeps them in `$APPDATA/.tureen/grants.json` (directory
`0700`, file `0600`, atomic replace), keyed by app id and manifest window
label, capped at 1024 entries and 1 MiB. The store is app-global, not
project-global, and is runtime-private like the override file: `fs`, the
asset route and process path arguments deny it with `reserved-path` even
when the page's scope allows `$APPDATA/**`. A persisted grant only adds an
allow rule; the window still needs `fs:read` (open) or `fs:read` and
`fs:write` (save), and deny rules win. See [module examples](modules.md#dialog).

A window with `"state": true` stores `x`, `y`, `width`, `height` and
`maximized` per label in `$APPDATA/window-state.json`, next to `visible`,
`fullscreen` and `decorations` when the platform reports them. The file is
loaded before the first window and applied before the first show; only
geometry and `maximized` are restored (the manifest still decides `visible`).
A malformed entry is ignored with a log line, a saved position outside every
screen is clamped to the nearest visible screen, and `center` applies only
when no usable entry exists. Moves and resizes save after a short debounce,
and a close or quit saves immediately. The page may rewrite the file when
its `fs:write` scope allows `$APPDATA/**`; the runtime validates every field
and clamps again, because geometry is not a security boundary.

`trafficLightPosition` and `window.create`'s same key apply on macOS only:
x moves the group and y raises the title-bar container to `close.height + y`
while the buttons keep their native y in that container, so their visible
offset from the window top grows with y (Tauri's result for the same value).
The runtime re-applies the inset after a title change, a resize and leaving
native fullscreen, where AppKit resets the button frames.
`window.getInfo` and `window.list` report `fullscreen`, the native
green-button state; Windows has no query and reports `false`.

Unknown top-level keys are errors. The parser and defaults are in
`runtime/src/core/manifest.cpp` and `manifest.h`. Use `tureen doctor`
inside the project to diagnose a manifest error.
