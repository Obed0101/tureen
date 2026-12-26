# Runtime Security Model

Status: **Draft**. Tureen does **not** claim security equivalent to Tauri or any
other framework. That claim requires an implementation, an external audit and
time in production. This document defines the model the implementation must
satisfy and how it will be verified.

## Assets to protect

| Asset | Examples |
|---|---|
| User data | Files, clipboard, credentials in OS stores, app databases |
| System integrity | Process execution, persistence (autostart), installed software |
| App integrity | Frontend assets, runtime binary, updates, plugins |
| Privacy | Location, camera, microphone, notifications, network identity |

## Threat model

| Adversary | Capability | Primary defenses |
|---|---|---|
| Malicious remote content | Script in a window that loads a remote URL, an ad, an iframe or a compromised CDN | Origin-bound capabilities, no IPC for unlisted origins, CSP, navigation control |
| XSS in the app's own frontend | Script running with the app's origin | Least-privilege capabilities, scoped permissions, argument validation, CSP |
| Malicious local process | Same user, tries to talk to the app | No listeners in release builds, no localhost IPC |
| Tampered package or update | Modified assets or binary on disk or in transit | Signed payload, OS code signing, signed updates, verified runtime downloads |
| Malicious or buggy plugin | Native code in-process or in a sidecar | Explicit trust prompt, hashes in lockfile, sidecars for crash/memory-fault isolation; **not** an OS sandbox; both run with user privileges |
| Malicious or buggy sidecar protocol peer | Sidecar process writing crafted frames, credit or results | Bounded frame/JSON parsing before allocation, strict state machines, host-side validation, no host operation dispatch |
| Memory-safety bug in the runtime | Crafted IPC input leading to corruption | Safe language features, bounded parsers, fuzzing, sanitizers, small attack surface |

Out of scope: a compromised OS or user account, WebView engine zero-days
(mitigated only by using the OS-updated engine), physical access.

## Capabilities, permissions and scopes

Concepts aligned with Tauri v2 so migration is mechanical, with three
deliberate differences listed below.

- **Permission**: a named right to call a set of operations, e.g. `fs:read`.
- **Scope**: constraints on arguments, e.g. path globs, URL patterns, allowed
  executables with typed arguments.
- **Capability**: grants permissions plus scopes to specific **windows** and
  **origins** (and optionally platforms).

```jsonc
{
  "id": "editor",
  "windows": ["main"],
  "origins": ["tureen://app"],            // default: only the packaged app origin
  "permissions": ["fs:read", "fs:write", "dialog:open"],
  "scopes": {
    "fs": { "allow": ["$DOCUMENT/MyApp/**"], "deny": ["**/.ssh/**"] }
  }
}
```

Differences from Tauri, intended as improvements (to be validated):

1. **Explainable denials.** Every denial returns which capability was missing
   and which scope rule failed (in dev builds the full explanation; in release
   builds a stable code without paths). The inspector shows the decision trace.
2. **Deny wins.** When capabilities overlap, an explicit deny anywhere beats an
   allow anywhere, and `tureen doctor` warns about overlapping grants.
3. **User-granted scopes are revocable.** Paths the user picked in a dialog are
   added to a session scope by default; persisting them is explicit, and both
   kinds are listable and revocable via the API.

### Enforcement point

```mermaid
flowchart LR
  M["Message from WebView"] --> O["Identify window + frame origin<br/>(from the engine, never from the message)"]
  O --> C["Find capabilities for window+origin"]
  C --> P{"Permission for op?"}
  P -- no --> D["E_PERMISSION_DENIED"]
  P -- yes --> V["Validate args against schema"]
  V --> S{"Scopes allow args?"}
  S -- no --> D
  S -- yes --> H["Dispatch handler"]
```

- The origin is taken from the engine's message metadata (frame URL / security
  origin), never from the message body.
- Sub-frames get no IPC unless their origin is explicitly listed.
- Checks happen in native code. The JS SDK has no security role.

### Phase 3 implementation

The engine is in [`runtime/src/core/policy.cpp`](../../runtime/src/core/policy.cpp);
the runtime calls it from one place, `check_call` in
[`runtime.cpp`](../../runtime/src/core/runtime.cpp). Status: implemented and
tested on Linux (**VERIFIED** by
[property tests](../../runtime/tests/test_policy.cpp) and the
[`modules` self-test](../../runtime/apps/modules/)). It has **not** had the
maintainer security review that this document requires.

| Rule | Implementation |
|---|---|
| Which operations are checked | Operations with a definition in [`runtime/ops`](../../runtime/ops/) ([ADR 0008](../decisions/0008-operation-definitions.md)). Commands that an app registers without a definition need no permission; the app's authorizer hook can still refuse them. |
| No policy | Every operation with a definition is denied. |
| Order | Platform support, then permission, then argument validation, then scope, then the app's authorizer hook. A permission denial does not reveal whether the arguments were valid. |
| Applicable capabilities | Window label and origin match (`*` and globs allowed), and the platform matches if the capability lists platforms. The origin comes from the engine; the default origin list is `tureen://app`. |
| Deny wins | A `deny` entry for the permission, or a scope deny rule that matches, in any applicable capability denies the call, even if another capability allows it. |
| Grants | `module:*` grants every permission of a module. Unknown permissions in `tureen.json` are configuration errors. |
| Scopes | Kinds `path`, `url` and `value`. Allow rules count only from capabilities that grant the permission; deny rules count from every applicable capability. A scope marked `required` denies unless an allow rule matches. |
| Missing scope value | Window operations without `label` act on the calling window, so the scope is checked against the caller's label. Other optional scope parameters that are absent are not checked. |
| Paths | Lexical normalization only: separators, `.` and repeated separators; relative paths and `..` segments are denied (`scope-value-invalid`). Matching is case-insensitive on Windows and macOS. Symlink resolution belongs to modules that touch the file system; Phase 3 has none. |
| Scope variables | `$APPDATA`, `$APPCONFIG`, `$APPCACHE`, `$APPLOG`, `$HOME`, `$TEMP`, `$RESOURCE`, `$EXEDIR`, `$DOCUMENT`, `$DOWNLOAD`. A variable's value is compared as literal text, so glob characters in a user's path do not widen a rule. An unknown or unresolved variable matches nothing. |
| Explanations | Errors carry `details` with `reason` and `permission`. Dev mode (`TUREEN_DEV=1`) adds the capability, the matching rule, the checked value and the full trace. `tureen permissions explain` prints the same decision without running the app. |

Stable reasons: `allowed`, `no-op-permission`, `no-capability`,
`permission-denied`, `scope-denied`, `scope-not-allowed`,
`scope-value-invalid`, `reserved-path`, `unsupported-platform`; the CLI adds
`invalid-arguments`.

`tureen doctor` (Phase 4) warns when two capabilities grant the same
permission to the same window and origin pattern, because removing it from
one of them would not revoke it. Origin globs are compared as text, so
overlaps between different origin patterns are not reported.

Not implemented yet: sub-frame origins (no IPC for sub-frames).

### Phase 6 implementation

The standard and optional modules of Phase 6 use the same engine. Status:
implemented and tested on Linux with unit tests against a fake platform
layer and GUI self-tests under Xvfb (**VERIFIED**,
[results](../../runtime/RESULTS.md#phase-6)). Windows and macOS return
`E_UNSUPPORTED` for the desktop services (**not implemented**). This code
has **not** had the maintainer security review that this document requires.

| Area | Implementation |
|---|---|
| Grants (rule 3) | A path picked in `dialog.open` or `dialog.save` becomes a grant for the calling window only: `fs:read` for open, and both `fs:write` and `fs:read` for save (the app must be able to read back what it wrote), the folder and everything below it for a folder pick. A repeated pick reuses the grant for the same path and kind instead of adding a duplicate. Session grants live in memory, end when the window closes, and are listed and revoked with `dialog.listGrants` and `dialog.revokeGrant`. With `persist: true` the pick is also stored in the app-global `$APPDATA/.tureen/grants.json` (directory `0700`, file `0600`, atomic replace) under the manifest window label; the store is capped at 1024 entries and 1 MiB and a malformed, oversized, duplicate or unknown-shape file is ignored with a log line. Persisted entries apply only to windows created from `tureen.json` `windows[]` with that label, never to `window.create`, and only while the window's static capabilities grant the matching permission. A dynamic window or an unavailable store falls back to a session grant and logs it. Both kinds become session-style allow rules: they never grant a permission by themselves, and deny rules in `tureen.json` still win. Symlinks are resolved again at use time, so a swapped target does not match. `dialog.listGrants` reports `persisted` and `addedAt`; a save pick appears twice for the same path, once read and once write. `dialog.revokeGrant` writes the deletion before the policy changes. **VERIFIED** by [`test_modules`](../../runtime/tests/test_modules.cpp) (restart, revoke, label and capability binding, symlink swap, deny wins, file guards and drop grants). Windows file modes are **UNVERIFIED**. |
| File system | The runtime checks the path lexically; the module then resolves symlinks and checks the resolved path again. On POSIX the final open uses `O_NOFOLLOW`, so a symlink swapped in after the check is not followed. A parent directory swapped between check and use is **not** caught: the window is narrowed, not closed. `fs.watch` checks its grant again before each event and stops when the grant is revoked. |
| Local-file assets | `tureen://app/__tureen/file?path=...` requires `fs:read` for the calling window, checks the requested path and the resolved path, refuses directories and non-regular files, and never falls through to packed assets. POSIX opens walk the canonical path with `O_NOFOLLOW` on every component and check the final handle with `fstat`. GET and HEAD only; Range handling is in [API_DESIGN](../core/API_DESIGN.md#asset-protocol). Large response bodies are not capped at 16 MiB; the dev listener and the GTK/Cocoa scheme paths stream them from the file in bounded chunks. A rangeless request returns 200 with `Accept-Ranges: bytes`, and only an unsatisfiable range returns 416. The route adds no authority beyond `fs.readFile`: no new permission. In `tureen dev`, `tureen-dev-runtime` also starts a loopback listener for media when `TUREEN_DEV_URL` is set: requests must carry a random per-session token in the path, the same `fs:read` and symlink checks apply, CORS allows only the configured dev origin, and a wrong or missing token gets 403. Its byte-channel routes additionally require the calling window's unguessable per-window token in `X-Tureen-Window-Token`; a missing or unknown window token gets 403 and never falls back to another window, and pending responses complete with 410 when the window closes. The listener is dev-only; production and `tureen build` open no socket. |
| Drag and drop | A dropped path is resolved and delivered only if `fs:read` allows it; the event reports how many were withheld. With `grant: "session"` or `"persistent"`, a path whose only obstacle is a missing allow rule becomes a user grant before the event is emitted; a path denied by a deny rule, a missing `fs:read` permission, a reserved path or an invalid path stays withheld and is never granted. A dynamic window gets a session grant when persistence is unavailable. `dragdrop.enable` without `grant` keeps the mode already set; the first enable defaults to `none`, no grant is added until a user drop, and `dragdrop.disable` clears the mode. **VERIFIED** by [`drop_grants`](../../runtime/tests/test_modules.cpp). |
| Close and quit | The close guard is opt-in per window (`window.setCloseGuard`, `window:close`, window scope; the target defaults to the calling window). With the guard on, the native close button, Cmd+W, `window.close` without `force` and app quit emit `window.close-requested` to that window and keep it open. The page answers with `window.close({force:true})` or `window.cancelClose()`; a second request while one is pending is coalesced and there is no timeout. The gate is a lifecycle control, not a security boundary: any page that can receive events can leave its own window open, and force quit remains available. A quit asks every guarded window and is cancelled while any remains guarded; it destroys no window. Only a window granted `window:close` with the target in its `window` scope can enable, cancel or force-close. **VERIFIED** by [`test_modules`](../../runtime/tests/test_modules.cpp) and [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) on macOS; GTK and Windows close handlers are **UNVERIFIED** in this phase. |
| Process | No shell. Only commands declared in `modules.process.commands` run. A command's `program` is a candidate list: an absolute path, a path under `$EXEDIR`, `$RESOURCE` or `$APPDATA`, or a bare name resolved in `PATH`; only those three variables expand for programs. The runtime uses the first existing, executable regular file and logs skipped candidates. A command with `allowOverride` may be pointed at another absolute, regular, executable file through `process.setProgramOverride` (`process:configure`); the runtime follows symlinks, stores the canonical path, and keeps the override app-global in `<app data>/.tureen/program-overrides.json` (directory `0700`, file `0600`). That directory is a registered private path: `fs` and the asset routes deny it with `reserved-path` even when `$APPDATA/**` is allowed. Setting or clearing an override writes an `info` audit record with the command and path. The override file is capped at 256 entries and 1 MiB; malformed, oversized, duplicate-key or unknown-shape content is ignored with a log line, and a missing or non-executable override at use time falls back to the manifest candidates. Each argument is a literal or a variable checked against an enum, a regex (whole match) or the `fs` scope after symlink resolution. The child gets only the declared environment plus the names in `inheritEnv`. POSIX only. **VERIFIED** on macOS by [`test_modules`](../../runtime/tests/test_modules.cpp); Linux is covered by the same POSIX code but was not run in this phase (**UNVERIFIED**). |
| HTTP | `http:fetch` needs a `url` scope rule. Redirects are not followed by the platform; each `Location` is checked against the scope before the next request, up to `maxRedirects` (default 5). Hop-by-hop and framing headers (`Host`, `Content-Length`, `Connection` and others) are refused. Responses are capped by `maxBytes` (default 16 MiB) and `timeoutMs`. No cookie jar is attached. |
| Shell | `shell.open` passes only `http`, `https`, `mailto` and `file` URLs that match the `shell` scope to the default handler. `shell.open` also accepts exactly one `path` instead of `url`, and `shell.reveal` accepts a `path`: both resolve symlinks, require an existing absolute regular file or folder, and require `fs:read` for the resolved path. macOS and Windows refuse programs, application bundles and executable file types; GTK refuses executable-bit files and `.desktop` entries. No path is passed through a shell. **VERIFIED** for the path checks and refusals by [`test_modules`](../../runtime/tests/test_modules.cpp) against the fake PAL and by [`test_pal_cocoa`](../../runtime/tests/test_pal_cocoa.mm) on macOS; GTK and Windows are **UNVERIFIED** (not built or run on those platforms in this phase). |
| Deep links | Schemes come from `modules.deeplink.schemes`; `http`, `https`, `file`, `tureen`, `javascript`, `data`, `about` and `blob` are refused. URLs arrive as untrusted strings. With `singleInstance` (Linux), the first instance owns the app id as a D-Bus name on the user's session bus and accepts up to 16 URLs from later launches; it delivers only URLs with a declared scheme, without control characters, and only to windows granted `deeplink:read`. Any process of the same user can send URLs this way, as it could by starting the app. Registering schemes with the OS is **not implemented**. |
| Updater | The manifest must carry a minisign signature from a key in `modules.updater.pubkeys`, name the app id and target, and have a newer version (no downgrades). Every file is checked by size and BLAKE3 before it is staged. Install keeps the previous files and restores them if a step fails. Signature checks use OpenSSL Ed25519 through the CLI's minisign code; no cryptographic primitive is implemented. Endpoints must be `https`, except loopback for tests. |

## Content and navigation

- Default CSP applied to packaged assets:
  `default-src 'self'; script-src 'self'; object-src 'none'; base-uri 'self'; frame-ancestors 'none'`
  plus the IPC/asset scheme sources. Developers can extend it; `tureen doctor`
  flags `unsafe-eval` and wildcard sources.
- The local-file route is on the app scheme, so `media-src 'self' blob:` and
  `img-src 'self' data: blob:` cover it. An app that replaces the CSP must
  keep `'self'` for those directives. On macOS 27 a dev page on
  `http://127.0.0.1` loads `tureen://` media with `Range` (**VERIFIED** in
  [test_pal_cocoa](../../runtime/tests/test_pal_cocoa.mm)); GTK and WebView2
  are **UNVERIFIED**, so the dev runtime also offers a loopback fallback.
  Production pages are same-origin. The fallback is authorized by a random
  per-session token in the URL path plus the same `fs:read` check. The token
  reaches the dev page because the page already has the app's authority; the
  runtime never logs it. A local process without the token gets 403.
- Navigation: top-level navigation outside the app origin is blocked unless
  allowed by `security.navigation.allow`; blocked external links open in the
  default browser only if `shell:open` is granted.
- New windows from `window.open` are denied by default.
- Remote content windows (for example a login page) get **no** capabilities
  unless a capability lists that exact origin.

## Paths

- All path arguments are canonicalized natively (resolve `..`, symlinks,
  Windows short names, UNC and device paths, case-insensitivity on macOS and
  Windows) before scope matching.
- Scope variables (`$APPDATA`, `$DOCUMENT`, …) expand to canonical directories.
- Operations use handle-relative opens where the OS supports them
  (`openat`-style) to narrow time-of-check/time-of-use races.
- Symlink traversal out of a scope is denied.
- Runtime-private paths are denied to every path scope with reason
  `reserved-path`, even when an allow rule matches. Modules resolve
  symlinks before the check; the private path is registered from the
  canonical app data location. The whole `$APPDATA/.tureen` directory is
  private: a page with `$APPDATA/**` cannot read or write the program
  override file or `grants.json` through `fs`, process path arguments
  cannot name them, and the asset route cannot serve them. **VERIFIED** by
  [`private_paths_deny_scopes`](../../runtime/tests/test_runtime.cpp),
  [`process_program_override_private_path`](../../runtime/tests/test_modules.cpp)
  and [`grants_private_path`](../../runtime/tests/test_modules.cpp).

## Process execution

- No generic shell. `process.spawn` accepts only executables declared in the
  manifest, each with a typed argument schema (fixed args, enum args,
  validated path args, regex-validated strings).
- A `program` candidate list does not widen the command: every candidate is
  app-authored, only `$EXEDIR`, `$RESOURCE` and `$APPDATA` expand, and a bare
  name is resolved in `PATH`. The first existing executable wins; a missing
  or non-executable candidate is skipped and logged.
- A user program override only changes the program of a command that opts in
  with `allowOverride`, never its arguments. The path must be absolute, a
  regular file and executable; the runtime follows symlinks and stores the
  canonical path. The app asks the user for the binary; the user's pick is
  the consent. The page needs `process:configure` (not in the default
  capability) and cannot supply a program path to `process.run` or
  `process.spawn`.
- The override store is opened with `O_NOFOLLOW`, tightened to `0600` in a
  `0700` directory, read with a 1 MiB cap and written atomically (temporary
  file, `fsync`, rename). The page's fs scope cannot reach it; see
  [Paths](#paths). An invalid entry at use time is ignored and the manifest
  candidates run.
- Environment is constructed explicitly; the parent environment is not
  inherited unless declared.
- Sidecars follow the same rule. A sidecar extension is launched by the
  runtime supervisor from a verified package/staged path, never through a
  shell, `PATH` lookup or `process.setProgramOverride`, with an explicit
  minimal environment and no arbitrary arguments from `tureen.json` or the
  page.

### Sidecar extensions

[ADR 0017](../decisions/0017-sidecar-first-native-extensions.md) proposes
sidecars as the default native extension mechanism. Security rules for the
proposed implementation:

- **Trust.** A sidecar runs with the app's/user's OS privileges and is
  trusted code. Process separation contains crashes and memory-corruption
  faults in the sidecar; it is **not** a sandbox for files, network or
  process access. Canonical path validation and capability checks protect the
  page's authority over what it can ask a plugin to do; they cannot stop a
  malicious native binary from opening files the user can open.
- **No listeners.** Sidecar communication uses anonymous inherited pipes on
  POSIX and explicit inherited pipe handles on Windows. Production opens no
  TCP/UDP/Unix socket, named pipe listener or loopback endpoint. No shell is
  involved.
- **Operation policy.** Sidecar operations are declared in the plugin's
  verified ops file and loaded only from the verified registry (dev package
  verified against `tureen.lock`; release baked into the app payload). The
  runtime never registers operations, permissions, scopes or events from a
  sidecar message. Every call passes the same platform, permission, schema,
  scope, canonical-path and app-authorizer checks before dispatch, with the
  sidecar handshake checked against the operations registered for the
  current target platform. Sidecars cannot invoke arbitrary host operations;
  host services are limited to results, declared events tied to a live call
  context, stream framing/credit/close and bounded stderr logs.
- **Path scopes and user-picked grants.** Dialog/drop grants remain
  `fs:read`/`fs:write` grants under the `fs` scope. A plugin path scope may
  declare `acceptsUserGrants: ["fs:read"]` (and/or `fs:write`) to accept
  those grants for a plugin operation under explicit constraints
  ([PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md#path-scopes-and-user-picked-grants)):
  the operation permission is still required, the capability granting it
  must also grant the specific accepted `fs` permission whose grant is used,
  grant window/manifest binding and recursive/tree semantics match existing
  grants, revoking the grant or removing the `fs` permission revokes plugin
  access immediately, plugin-scope and `fs`-scope deny rules both win, and
  reserved private paths remain denied. Grants never grant a plugin
  permission or apply to a plugin scope that did not opt in. A plugin path
  scope without `acceptsUserGrants` requires static plugin scope rules.
- **Path validation and TOCTOU.** For a path scope the runtime resolves
  symlinks, rejects reserved private paths, canonicalises and checks the
  path before dispatch. v1 sends the canonical path to the sidecar, not an
  opened file descriptor or handle; the sidecar opens the path itself. A
  path or symlink swapped between the runtime check and the sidecar's later
  open is therefore a residual time-of-check/time-of-use race. The runtime
  check protects the page's capability boundary (what a page may ask a
  plugin to access); it is not isolation against a malicious sidecar or a
  local filesystem attacker. Sidecar helpers should use safe-open semantics
  where available (`openat`/`O_NOFOLLOW` and rechecking the resolved path on
  POSIX, reparse-point checks on Windows); host-opened handles/fd passing is
  future hardening, not in v1. This residual risk must be stated in plugin
  review guidance and tests cover pre-dispatch symlink/canonical checks.
- **Integrity.** `tureen.lock` version 2 pins the package manifest, the
  plugin's ops file and target binaries by size and BLAKE3. Build and dev
  refuse mismatches;
  the runtime verifies the staged binary hash before first spawn and after
  restart. Registry package signatures are future work.
- **Protocol parsing.** Every frame, control JSON message, result and event
  is untrusted input: length limits checked before allocation, bounded
  UTF-8/JSON depth, duplicate/unknown keys rejected, strict stream/credit/
  call state machines, bounded buffers and tombstones, no recursion without
  limits. Violations terminate and quarantine the plugin with `E_PROTOCOL`
  and release resources without crashing the runtime.
- **Resource limits.** Runtime-enforced caps bound processes, calls, streams,
  frame sizes, buffered bytes, log rate and timeouts. OS memory limits and
  sandboxing are **not implemented**; a sidecar can allocate memory within
  the user's OS limits.
- **Lifecycle.** One plugin crash fails that plugin's in-flight work with
  `E_PLUGIN_CRASHED` and leaves other plugins, modules and windows alive.
  Restart uses bounded backoff and repeated or protocol failures quarantine
  the plugin. Window close cancels only that window's work; app quit
  terminates the sidecar process tree/job object after a grace period.
- **Platform signing.** Sidecar executables travel inside the signed app
  package and must be covered by macOS codesign/notarization and Windows
  Authenticode hooks where configured. Linux preserves the executable bit.
  iOS sidecars are not supported (spawning child processes is not part of the
  app model); mobile sidecar support is **not implemented**.

## Integrity

| Item | Mechanism |
|---|---|
| Runtime downloads | Signed manifests + BLAKE3 hashes ([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#download-and-verification)) |
| App payload | Hash of manifest and assets embedded at build time and verified at startup; OS code signing covers the bundle |
| Updates | Ed25519-signed update manifests; downgrade protection; staged install with rollback |
| Plugins | Hashes pinned in `tureen.lock`; signatures for registry packages; sidecar binaries verified before spawn and the operation table baked into the app payload ([ADR 0017](../decisions/0017-sidecar-first-native-extensions.md)) |

Phase 5 status ([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#implementation-status-phase-5)):

- **Runtime downloads: implemented.** The CLI verifies a minisign
  signature over each manifest with keys pinned at build time, checks that
  the manifest names the requested version, target, profile and flavor (so
  an origin cannot substitute another signed artifact or an older
  version), checks every blob's size and BLAKE3 hash before it enters the
  store, and records the manifest hash in `tureen.lock`. A later manifest
  with a different hash for a locked runtime fails with `E_LOCK_MISMATCH`.
  Store blobs are re-hashed when copied into a build. Tamper cases are
  tested in CI ([results](../../runtime/RESULTS.md#phase-5)).
- **App payload: partly implemented.** The `.tpak` index holds a BLAKE3
  hash per asset, but `tureen-runtime` does not verify it at startup
  (**not implemented**; it would add BLAKE3 to the runtime). Until then
  the integrity of an installed app relies on OS code signing, which
  `tureen build --sign-command` hooks in.
- **Release key rotation and revocation: not implemented.** A compromised
  release key needs a new CLI build with a new pinned key. A signed
  advisory index with runtime revocation is proposed in
  [ADR 0012](../decisions/0012-runtime-and-cli-security-patches.md)
  (**not implemented**, pending security review).
- **App updates: implemented** by the `updater` module: minisign-signed
  manifests, BLAKE3 per file, no downgrades, a trial start with rollback
  ([Ship updates](../../docs/guides/updates.md)). Sidecar plugins (milestone 1)
  are implemented on Linux with lockfile version 2, `.tpak` format 2 and
  JS-to-native input streams; Windows/macOS supervisor/staging checks pass on
  hosted runners, while macOS WKWebView upload engine checks, real Apple
  notarization and the media benchmark remain open
  ([ADR 0017](../decisions/0017-sidecar-first-native-extensions.md),
  [native extensions guide](../../docs/guides/native-extensions.md)).

## Memory safety

The runtime is written in hardened C++
([ADR 0004](../decisions/0004-runtime-language.md)), not in a language with
Rust's compile-time memory safety guarantees. This is an explicit, accepted
risk with these mitigations:

1. **Small trusted computing base.** Minimal runtime targeted at well under
   10k lines of first-party native code for the core and bridge.
2. **Hardened builds.** Release runtimes keep standard-library assertions,
   `_FORTIFY_SOURCE`, stack protection, automatic variable initialization and
   trapping checks for signed overflow, bounds and shifts
   ([hardening results](../../experiments/phase1/hardening/RESULTS.md)).
   Windows builds use `clang-cl` with MSVC STL hardening, `/GS`, Control
   Flow Guard and CET compatibility. Size arithmetic on external input and
   copies into fixed-size buffers use checked helpers, because Windows has
   no `_FORTIFY_SOURCE`. ASan and UBSan run in CI for all native code.
3. **Bounded parsing.** All external input (IPC, config, update manifests,
   asset packs, pairing messages) is parsed by bounded, allocation-limited
   parsers with explicit length checks; no recursion without depth limits.
4. **Allocator discipline.** Arena allocation per request where possible;
   General-purpose allocator with leak and double-free detection in debug and
   test builds.
5. **Fuzzing.** Continuous coverage-guided fuzzing of every parser and the
   dispatch state machine; fuzz corpora checked into the repository.
6. **Concurrency rules.** UI objects only on the main thread; message passing
   between threads; no shared mutable state without documented ownership;
   thread sanitizer runs in CI where the toolchain supports it.
7. **Static analysis** and compiler warnings as errors for C++, C and
   Objective-C++.
8. **External audit** before 1.0, published.

Residual risk, stated plainly: use-after-free and data races are prevented by
discipline, tests, fuzzing and tooling, not by the compiler. Benchmarks and
audits, not language choice alone, determine whether this is acceptable.

**Verification of the mitigation targets.** These are requirements, not a
claim that all platforms meet them. See the [safety profile](CPP_SAFETY_PROFILE.md),
[ADR 0018](../decisions/0018-layered-cpp-memory-safety.md) and
[versioned results](../../runtime/RESULTS.md#integrated-c-safety-checks).

1. Count core, headers and bridge lines at the tested revision. The NF-1
   target does not include every native module or platform adapter.
2. Compare [compile commands and ELF properties](../../runtime/ci/check_hardening.py)
   to the [flag list](../../runtime/cmake/hardening.flags). A successful
   compiler probe does not establish enforcement on a device.
3. Run parser boundary tests and the [fuzz campaign](../../runtime/ci/fuzz_campaign.py).
   These do not prove that every input path has a memory cap.
4. Inspect the `sanitize` stage of the [Linux checks](../../runtime/ci/linux.sh)
   for ASan and UBSan failures. App leak detection is disabled for GTK and
   WebKit caches; leak freedom and universal arena use are **UNVERIFIED**.
5. Check each target and seed set against the [coverage inventory](../../runtime/fuzz/COVERAGE.md).
   A smoke run is not a continuous campaign.
6. Require CTest, GTK self-test JSON and the TSan summary together. Review
   [library exclusions](../../runtime/ci/tsan.supp) separately. A zero report
   count alone is insufficient.
7. Inspect the [diagnostic inventory](../../runtime/ci/safety_report.py),
   [marker check](../../scripts/check-unsafe-markers.py) and first-party
   [build flags](../../runtime/CMakeLists.txt). Full Layer 1 enforcement is
   **UNVERIFIED** until all diagnostic groups and platforms pass.
8. Require a published independent audit of the release configuration.
   Internal tests and maintainer review cannot substitute for it.

## Verification plan

- Unit and negative tests for every permission and scope type.
- Property tests: no operation runs without a matching capability.
- Fuzzing targets: envelope decoder, JSON parser, path canonicalizer, glob
  matcher, asset pack reader, update manifest parser.
- Release checks: no dev bridge, no listeners, no debug flags (see
  [DEVELOPMENT_SECURITY](DEVELOPMENT_SECURITY.md#release-verification)).
- Third-party audit report published before 1.0.
