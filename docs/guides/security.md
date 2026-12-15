# Grant a window only what it needs

Find the operation's permission and scope in the [API reference](../reference/README.md).
To read notes under the app data directory, add this entry to the
manifest's `capabilities` array:

```json
{
  "id": "read-notes",
  "windows": ["main"],
  "permissions": ["fs:read"],
  "scopes": { "fs": { "allow": ["$APPDATA/notes/**"] } }
}
```

Check a concrete request without running the app:

```sh
tureen permissions explain fs.readTextFile --window main \
  --var APPDATA=/data/app --args '{"path":"/data/app/notes/one.txt"}'
```

Change the path to `/data/app/other.txt`: with only the grant above,
the required allow rule no longer matches. A matching deny takes priority
over an allow. Narrow the window, origin and platform selectors rather
than granting every window access.

A native dialog can grant a user-selected path to the calling window
until it closes; the window still needs the underlying permission. The
offline CLI cannot see session grants. CSP limits what page content can
load; it does not replace capability checks. See the
[security model](../../specs/security/SECURITY_MODEL.md#phase-3-implementation)
for the distinction between implemented checks and design goals.

## Native extension sidecars

A sidecar plugin is a separate native process with the user's OS
privileges; it is not an OS sandbox. Page access to its operations still
goes through the same capability, permission, schema, scope and authorizer
checks as core operations before the sidecar is contacted. Path arguments
in plugin scopes are canonicalised and checked against runtime-private
paths before dispatch, and sidecar results and events are validated against
the declared schemas. A plugin path scope only accepts user-picked `fs`
grants when it opts in with `acceptsUserGrants`; deny rules on either scope
win. The lockfile pins manifests, ops files and target binaries by size and
BLAKE3, and binaries are verified again before a spawn or restart.

Read the [native extensions guide](native-extensions.md) and the
[sidecar section of the security model](../../specs/security/SECURITY_MODEL.md#sidecar-extensions)
for the full trust boundary and the residual path-swap risk.
