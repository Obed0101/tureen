# 0012. Security patches for the shared runtime and the CLI

- Status: **Proposed**. Needs a maintainer review focused on security
  before it is accepted ([AGENTS](../../AGENTS.md#security-sensitive-areas)).
- Date: 2026-12-11

## Context

Every packaged app carries its own copy of a prebuilt runtime from the
store ([ADR 0003](0003-prebuilt-runtime-host.md),
[ADR 0009](0009-runtime-store-and-pack-formats.md)). Developers share one
verified runtime per version, target and profile on their machines; users
do not share anything. Four facts follow:

- A fix in the runtime reaches a user only when the app's developer builds
  the app again and ships it, with the [`updater` module](../../docs/guides/updates.md)
  or an installer. There is no system runtime to patch in place.
- `tureen.lock` pins the BLAKE3 hash of each runtime manifest. A project
  with a lock entry keeps building the same bytes, even after the CLI moves
  to a newer runtime. Without a lock entry, `tureen build` uses the runtime
  whose version equals the CLI's version.
- Nothing tells a developer that a runtime or CLI version has a known
  vulnerability. Release key rotation and revocation are
  **not implemented** ([security model](../security/SECURITY_MODEL.md#integrity)).
- The CLI does not update itself. It comes from release assets or package
  managers ([releasing](../../docs/guides/releasing.md)).

Phase 9 verifies the release path, and the updater now works on Linux,
Windows and macOS ([results](../../runtime/RESULTS.md#updater-on-windows-and-macos)).
The missing piece is how a fix travels from the project to developers, and
how a bad release is withdrawn.

## Options considered

1. **How developers learn about fixes.**
   a. Release notes only.
   b. A signed advisory index at the release origin, read by the CLI.
   c. A full update framework such as
      [TUF](https://theupdateframework.github.io/specification/latest/) (roles,
      thresholds, delegations).
2. **How an app accepts a patched runtime.**
   a. Builds float to the newest patch automatically.
   b. The lock stays authoritative; moving it is an explicit command, and
      the CLI says when the lock is behind.
3. **Revocation of a bad runtime release.**
   a. Delete it from the origin.
   b. Mark it revoked in the signed index; builds refuse it.
   c. Certificate-style revocation lists per key.
4. **Updating the CLI.**
   a. A self-replacing CLI updater.
   b. The CLI reports a newer version and advisories; package managers
      and release assets install it.

## Decision

1. **A signed advisory index (1b), not implemented yet.** The release
   origin serves `channel/stable.json` and its `.minisig`, signed with the
   release key and checked by the same minisign code path as runtime
   manifests (OpenSSL Ed25519; no new cryptography). It lists the latest
   CLI and runtime versions and advisories: an id, affected and fixed
   versions of `runtime` and `cli`, severity and a link. Two fields borrow
   TUF's protection against replay and freeze attacks: a `serial` that
   must not go down (the CLI stores the highest one it accepted) and an
   `expires` time after which the CLI warns that it cannot tell whether
   advisories are current. The full TUF role model (1c) is out of scope
   until there are several signers.
2. **The lock stays authoritative (2b).** A build never moves to another
   runtime without a command. **Implemented now:** `tureen build` reports
   when `tureen.lock` pins a runtime version that differs from the CLI's
   (`lock.runtimeVersion` and `lock.cliVersion` in `--json`, a note for
   people). It is a local comparison and needs no network. **Not
   implemented:** `tureen runtime upgrade`, which would move the lock to
   the newest runtime of the same minor version from the channel, and an
   advisory check during `tureen build`.
3. **Revocation through the index (3b), not implemented yet.** An advisory
   can mark runtime versions as revoked. `tureen build` then refuses them
   with `E_REVOKED` unless `--allow-revoked` is given, and
   `tureen cache verify` lists them. Deleting a release from the origin
   (3a) is not enough: mirrors and stores keep it. Revoking a key needs the
   signed key list that [ADR 0009](0009-runtime-store-and-pack-formats.md#consequences)
   already calls for; until then a new key needs a new CLI build.
4. **No self-replacing CLI (4b).** `tureen version --check` (not
   implemented) will read the index and report a newer CLI and the
   advisories that affect the running one. It never downloads or replaces
   itself: package managers and signed release assets own the binary, and
   a self-updater would need write access to its own install directory.

Apps in the field are patched by their developers. The project publishes
the fixed runtime and an advisory; the developer upgrades the lock,
rebuilds and publishes an app update with `tureen publish`. The updater
already refuses downgrades, so an attacker cannot push users back to a
revoked version with an old signed app manifest.

## Consequences

- A fix still depends on each app developer shipping an update. That is
  the cost of not having a system runtime; the advisory index and the
  lock note shorten the time to notice, not the time to ship.
- An attacker who controls the network can hide new advisories until
  `expires`, but cannot forge them or roll the serial back.
- The index adds one signed file to every release and a step to the
  [release guide](../../docs/guides/releasing.md). Losing the release key
  still needs a new CLI build until the signed key list exists.
- Offline builds keep working; the CLI warns instead of failing when the
  index is missing or expired, except for revoked versions it already
  knows.

## Implementation status

| Part | Status |
|---|---|
| Lock behind the CLI: note in `tureen build` and `lock` in `--json` | Implemented |
| Signed advisory index (`channel/stable.json`) | **not implemented** (design) |
| `tureen runtime upgrade` | **not implemented** |
| Revocation (`E_REVOKED`, `--allow-revoked`, `cache verify`) | **not implemented** (design) |
| Signed key list and key rotation | **not implemented** ([ADR 0009](0009-runtime-store-and-pack-formats.md)) |
| `tureen version --check` | **not implemented** (design) |
| Maintainer security review of this ADR | Pending |
