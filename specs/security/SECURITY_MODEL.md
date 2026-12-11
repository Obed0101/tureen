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
| Malicious or buggy plugin | Native code in-process | Explicit trust prompt, hashes in lockfile, sidecars for isolation; **not** a sandbox |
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
   added to a session scope by default; persisting them is explicit and
   listable/revocable via the API.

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
| Scope variables | `$APPDATA`, `$APPCONFIG`, `$APPCACHE`, `$APPLOG`, `$HOME`, `$TEMP`, `$RESOURCE`, `$DOCUMENT`, `$DOWNLOAD`. A variable's value is compared as literal text, so glob characters in a user's path do not widen a rule. An unknown or unresolved variable matches nothing. |
| Explanations | Errors carry `details` with `reason` and `permission`. Dev mode (`TUREEN_DEV=1`) adds the capability, the matching rule, the checked value and the full trace. `tureen permissions explain` prints the same decision without running the app. |

Stable reasons: `allowed`, `no-op-permission`, `no-capability`,
`permission-denied`, `scope-denied`, `scope-not-allowed`,
`scope-value-invalid`, `unsupported-platform`; the CLI adds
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
| Session grants (rule 3) | A path picked in `dialog.open` or `dialog.save` becomes a grant for the calling window only: `fs:read` for open, `fs:write` for save, the folder and everything below it for a folder pick. Grants live in memory, end when the window closes, and are listed and revoked with `dialog.listGrants` and `dialog.revokeGrant`. Persisting them is **not implemented**. Deny rules in `tureen.json` still win over a grant. |
| File system | The runtime checks the path lexically; the module then resolves symlinks and checks the resolved path again. On POSIX the final open uses `O_NOFOLLOW`, so a symlink swapped in after the check is not followed. A parent directory swapped between check and use is **not** caught: the window is narrowed, not closed. `fs.watch` checks its grant again before each event and stops when the grant is revoked. |
| Drag and drop | Dropped paths are resolved and delivered only if `fs:read` allows them; the event reports how many were withheld. A drop does not create a grant. |
| Process | No shell. Only commands declared in `modules.process.commands` run. Each argument is a literal or a variable checked against an enum, a regex (whole match) or the `fs` scope after symlink resolution. The child gets only the declared environment plus the names in `inheritEnv`. POSIX only. |
| HTTP | `http:fetch` needs a `url` scope rule. Redirects are not followed by the platform; each `Location` is checked against the scope before the next request, up to `maxRedirects` (default 5). Hop-by-hop and framing headers (`Host`, `Content-Length`, `Connection` and others) are refused. Responses are capped by `maxBytes` (default 16 MiB) and `timeoutMs`. No cookie jar is attached. |
| Shell | `shell.open` passes only `http`, `https`, `mailto` and `file` URLs that match the `shell` scope to the default handler. |
| Deep links | Schemes come from `modules.deeplink.schemes`; `http`, `https`, `file`, `tureen`, `javascript`, `data`, `about` and `blob` are refused. URLs arrive as untrusted strings. With `singleInstance` (Linux), the first instance owns the app id as a D-Bus name on the user's session bus and accepts up to 16 URLs from later launches; it delivers only URLs with a declared scheme, without control characters, and only to windows granted `deeplink:read`. Any process of the same user can send URLs this way, as it could by starting the app. Registering schemes with the OS is **not implemented**. |
| Updater | The manifest must carry a minisign signature from a key in `modules.updater.pubkeys`, name the app id and target, and have a newer version (no downgrades). Every file is checked by size and BLAKE3 before it is staged. Install keeps the previous files and restores them if a step fails. Signature checks use OpenSSL Ed25519 through the CLI's minisign code; no cryptographic primitive is implemented. Endpoints must be `https`, except loopback for tests. |

## Content and navigation

- Default CSP applied to packaged assets:
  `default-src 'self'; script-src 'self'; object-src 'none'; base-uri 'self'; frame-ancestors 'none'`
  plus the IPC/asset scheme sources. Developers can extend it; `tureen doctor`
  flags `unsafe-eval` and wildcard sources.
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

## Process execution

- No generic shell. `process.spawn` accepts only executables declared in the
  manifest, each with a typed argument schema (fixed args, enum args,
  validated path args, regex-validated strings).
- Environment is constructed explicitly; the parent environment is not
  inherited unless declared.
- Sidecars follow the same rule.

## Integrity

| Item | Mechanism |
|---|---|
| Runtime downloads | Signed manifests + BLAKE3 hashes ([RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md#download-and-verification)) |
| App payload | Hash of manifest and assets embedded at build time and verified at startup; OS code signing covers the bundle |
| Updates | Ed25519-signed update manifests; downgrade protection; staged install with rollback |
| Plugins | Hashes pinned in `tureen.lock`; signatures for registry packages |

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
  ([Ship updates](../../docs/guides/updates.md)). **Plugins: not
  implemented** (later phases).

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

## Verification plan

- Unit and negative tests for every permission and scope type.
- Property tests: no operation runs without a matching capability.
- Fuzzing targets: envelope decoder, JSON parser, path canonicalizer, glob
  matcher, asset pack reader, update manifest parser.
- Release checks: no dev bridge, no listeners, no debug flags (see
  [DEVELOPMENT_SECURITY](DEVELOPMENT_SECURITY.md#release-verification)).
- Third-party audit report published before 1.0.
