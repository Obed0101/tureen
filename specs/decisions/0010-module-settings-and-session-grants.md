# 0010. Module settings, session grants and runtime profiles

- Status: **Accepted** (2026-12-10)
- Date: 2026-12-10

## Context

Phase 6 adds fourteen modules. Three of them need settings that are not
permissions: the commands `process` may run, the URL schemes `deeplink`
claims, and the endpoint and keys of `updater`. The dialog module must let a
user give the app a file outside its static scope, as rule 3 of the
[security model](../security/SECURITY_MODEL.md#capabilities-permissions-and-scopes)
requires. And the release runtime must not grow by every module when an app
needs none of them ([ADR 0007](0007-module-selection.md)). Apps write these
settings into `tureen.json`, so changing their shape later breaks apps.

## Options considered

1. **Where settings live.** Inside capabilities (next to scopes); in a
   top-level `modules` object; in separate files per module.
2. **User-picked paths.** Return a path and let the app widen its scope in
   `tureen.json`; a persistent grant store; an in-memory grant per window.
3. **Which modules a runtime contains.** One runtime with every module;
   build-time profiles; loadable plugins.

## Decision

1. **A top-level `modules` object** holds settings. Capabilities stay about
   who may call what; a setting such as a command line or an update key is
   the same for every window. Only `process`, `deeplink` and `updater` take
   settings; unknown modules and keys are errors. Process commands declare
   a program and typed arguments (literal, `enum`, `regex`, `path`), so the
   page never builds a command line. The dev runtime refuses a reload that
   changes `modules`.
2. **Session grants** are in-memory scope entries for one window, created
   only by a native file dialog the user answered: `fs:read` after open,
   `fs:write` after save, a whole tree after a folder pick. The policy
   engine treats them as an extra capability with allow rules only, so
   deny rules still win. Apps list and revoke them; closing the window
   drops them. Persistent grants are deferred.
3. **Build-time profiles**: `minimal` (core modules), `standard` (core and
   std) and `full` (all). The release runtime defaults to `minimal`; sample
   apps and the dev runtime use `full`. Operations of a module that is not
   in the build are not registered, and calls to them fail with
   `E_UNSUPPORTED` ("unknown operation").

## Consequences

- `tureen.json` has one place to audit for commands, schemes and update
  keys. Session grants reuse the scope matcher, and the dev-mode trace
  names the grant that allowed a call; `tureen permissions` does not see
  them because they exist only at run time.
- A user's pick never widens access for other windows or later sessions;
  apps that need lasting access must declare it or wait for persistent
  grants.
- An app that uses an optional module needs a runtime built with the
  `standard` or `full` profile; publishing those runtime variants is part
  of release engineering and is **not implemented**.
- Platform services behind the modules exist only on Linux; Windows and
  macOS return `E_UNSUPPORTED` until their platform layers are written.
