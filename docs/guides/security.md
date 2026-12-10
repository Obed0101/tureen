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
