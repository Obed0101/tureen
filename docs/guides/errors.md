# Error codes

Every `tureen` error has a stable code. Human output prints it as
`error[E_CODE]: message`, followed by a `fix:` line when there is one and a
`docs:` link to the code's section on this page. With `--json` the same
error is one object on stdout; [CLI output and errors](cli-output.md#errors)
describes its fields. Codes are only added within a minor version.

The exit code column is the usual process exit code
([exit codes](cli-output.md#exit-codes)). A code that several commands use
can map to more than one exit code; the `exit` field of the JSON error is
authoritative.

Errors from a dev session or from a runtime operation (for example
`tureen call`, `tureen act` or `tureen eval`) keep the code that the session
or the operation returned. Operation codes are listed in
[API design](../../specs/core/API_DESIGN.md#errors).

## Codes

### E_ALREADY_EXISTS

Exit 1. An operation tried to create something that exists. Pick another
name or remove the existing item first.

### E_ASSETS

Exit 3. The frontend files cannot be packed or installed: a symbolic link, a
special file, an I/O error, a size limit, or a start page that is not in the
packed directory. Check `frontend.dist` (or `frontend.root`) and the window
URLs in `tureen.json`.

### E_BUNDLE

Exit 3. A `bundle` entry in `tureen.json` cannot be staged: the path is
missing during `tureen build`, leaves the project through a symbolic link, or
the destination already exists in the app. Check `bundle.externalBin`,
`bundle.resources` and `bundle.icon`, or run `tureen doctor`.

### E_BUSY

Exit 1. The resource is in use by another operation. Retry later.

### E_CANCELLED

Exit 1. The operation was cancelled before it finished.

### E_CONFIG

Exit 3. `tureen.json`, a test file or a project setting is invalid or
missing. The message names the field. Run `tureen doctor` in the project.

### E_DEVICE_LOCKED

Exit 1. Another client (a test run or an agent) holds the dev session lock.
Retry when it finishes; `tureen session info` shows the session.

### E_DEVICE_OFFLINE

Exit 9. The MCP server was given an unknown device ID. List devices first.

### E_DEV_SERVER

Exit 4. Vite did not start. The lines printed before the error are Vite's
output; fix the project and run `tureen dev` again.

### E_ENVIRONMENT

Exit 4. A host requirement is missing, for example the CLI cannot locate its
own executable. Run `tureen doctor`.

### E_EVAL

Exit 1. The expression passed to `tureen eval` threw in the page. Page
errors are in `tureen logs --level error`.

### E_EVIDENCE

Exit 1. A private evidence bundle cannot be written. Check the permissions of
`.tureen/evidence` in the project.

### E_EXISTS

Exit 2. `tureen create` was pointed at a file or at a directory that already
has a `tureen.json`. Choose another directory.

### E_FRONTEND_BUILD

Exit 1. `frontend.buildCommand` failed during `tureen build`. Run the command
by hand to see its error, or pass `--skip-frontend` when the output is
already built.

### E_HASH_MISMATCH

Exit 6. A downloaded or stored file does not match the size or BLAKE3 hash in
its signed manifest. Retry, or use another origin. Do not bypass the check.

### E_INSECURE_ORIGIN

Exit 2. A plain `http://` origin was given for runtime downloads. Use an
`https://` URL or a local directory.

### E_INTERNAL

Exit 1. An unexpected failure inside the CLI or the dev session. Retry; if
it repeats, report it with the command and its `--json` output.

### E_INVALID_ARGUMENT

Exit 2 from `tureen agent` and MCP argument checks, exit 1 from operations.
An argument does not match the operation's schema. See
`tureen schema ops --json`.

### E_IO

Exit 1. A file cannot be read or written. The message names it.

### E_LIMIT

Exit 1. A size or count limit was reached, for example the checkpoint limit
of a dev session.

### E_LOCKFILE

Exit 3. `tureen.lock` is not a valid lockfile. Delete it and run
`tureen runtime fetch`.

### E_LOCK_MISMATCH

Exit 6. The signed runtime manifest differs from the one recorded in
`tureen.lock`. If the release was re-signed on purpose, delete the entry from
`tureen.lock`.

### E_MANIFEST

Exit 6. A runtime manifest is malformed or lacks a required file.

### E_MANIFEST_MISMATCH

Exit 6. The origin served a signed manifest for a different runtime than
requested. Do not use that origin.

### E_MIGRATE

Exit 3. `tureen migrate` cannot read the source project. Review the project
and the [migration guide](migrating.md).

### E_NAVIGATED

Exit 1. The page navigated or reloaded while a request was waiting for it.
Run `tureen snapshot` and retry.

### E_NETWORK

Exit 5. A download failed (connection, TLS or HTTP status). Check the network
and the origin (`--origin`).

### E_NOT_FOUND

Exit 3 when no test matches; exit 5 when a download is missing at the origin;
exit 1 from operations. The message names what was not found.

### E_NOT_IN_STORE

Exit 9. A runtime is not in the store and `--offline` was given. Run
`tureen runtime fetch` while online, or `tureen cache import <dir>`.

### E_NO_DIST

Exit 3. The frontend output directory does not exist. Run the frontend build
or set `frontend.dist` in `tureen.json`.

### E_NO_HOME

Exit 4. No cache directory was found for the store. Set `TUREEN_HOME`.

### E_NO_ORIGIN

Exit 4. No release origin is configured, or the origin directory does not
exist. Pass `--origin` or set `TUREEN_RELEASE_ORIGIN`.

### E_NO_PROJECT

Exit 3. No `tureen.json` in the directory or its parents. Run
`tureen create <dir>` or pass `--project`.

### E_NO_TRUSTED_KEY

Exit 6. This build of the CLI has no pinned release key, so it cannot verify
downloads. Use a release build, or build with `-DTUREEN_TRUSTED_KEYS`.

### E_PACKAGE

Exit 1. The archive or package step of `tureen build` failed. The packager's
own output is on stderr.

### E_PACKAGE_TOOL

Exit 4. A host packaging tool for the requested `--format` is missing
(`dpkg-deb`, `rpmbuild`, `makensis`, `wixl` or `mksquashfs`). Install it or
pick another format.

### E_PERMISSION_DENIED

Exit 7. The calling window has no capability that grants the operation, or a
deny rule or scope matched. See why with
`tureen permissions explain <operation>`.

### E_PLUGIN_CRASHED

Exit 1 from a sidecar operation. The sidecar process exited or crashed while
a call or stream was active. In-flight calls fail; the runtime restarts the
plugin with bounded backoff, then quarantines it after repeated crashes.
See `tureen logs`.

### E_PROTOCOL

Exit 1 from a sidecar operation. The sidecar sent a malformed frame or
control message, failed the handshake/version/ops check, or returned an
invalid result or event. The runtime terminates and quarantines the plugin
for the app session. Check the sidecar package and run `tureen plugin
verify`.

### E_RECORDING

Exit 3. The recording passed to `tureen replay` is missing or invalid.

### E_RUNTIME_GONE

Exit 9. The dev runtime is no longer connected to the session. Check
`tureen logs --level error` and restart `tureen dev`.

### E_RUNTIME_MISSING

Exit 4. `tureen-dev-runtime` was not found next to the CLI, in the store or
on `PATH`. Run `tureen runtime fetch --flavor dev`, or set
`TUREEN_DEV_RUNTIME`.

### E_RUNTIME_START

Exit 4. The dev runtime executable cannot be started. Run `tureen doctor`.

### E_SESSION_AMBIGUOUS

Exit 2. More than one dev session runs for the project. Pass
`--session <id>` (see `tureen session list`).

### E_SESSION_DIR

Exit 4. The private session directory cannot be created or is not owned by
this user with mode 0700, or the socket path is too long.

### E_SESSION_NOT_FOUND

Exit 9. No dev session runs for the project or with that ID. Start one with
`tureen dev --detach`.

### E_SESSION_START

Exit 1 or 4. The dev session did not start. The message names the log file
or the runtime error; check the display and the dev runtime with
`tureen doctor`.

### E_SESSION_UNAVAILABLE

Exit 9. The session socket does not answer. Run `tureen session list`, or
start a session with `tureen dev --detach`.

### E_SIGNATURE

Exit 6. A runtime manifest or an update failed its signature check. Do not
use that origin.

### E_SIGN_FAILED

Exit 1. A signing or notarization step of `tureen build` failed: the
`--sign-command` exited non-zero or left a symbolic link in the staged app;
`--codesign` failed on a nested Mach-O file, a nested `.app`/`.xpc` bundle or
the app; `notarytool` did not report `status: Accepted`; or `stapler` could
not staple or validate the ticket. No signed artifact is written. A missing
tool or platform returns `E_UNSUPPORTED` instead.

### E_STALE_REF

Exit 1. An element ref is from an older snapshot generation and no longer
identifies one element. Run `tureen snapshot` and use the new refs.

### E_STORE_CORRUPT

Exit 6. A store blob is missing or corrupt. Run `tureen cache verify`, then
fetch the runtime again.

### E_TEST

Exit 10. A test failed. The result names the evidence bundle
(`tureen evidence get <ev_id>`).

### E_TIMEOUT

Exit 1 from dev sessions, 4 when a test window does not load, 10 when a test
does not finish. Retry, and check `tureen logs --level error`.

### E_TOOLCHAIN

Exit 4. A TypeScript test needs `tsc` with `--noCheck` support on `PATH`.
Plain `.test.js` files need no compiler.

### E_UNAVAILABLE

Exit 1. A local service of the dev session, such as the inspector, cannot
start.

### E_UNSAFE

Exit 1. `tureen clean` refused to remove `.tureen` because it is a symbolic
link.

### E_UNSUPPORTED

Exit 4 or 9. The command or operation is not available in this build or on
this platform. The message says which.

### E_USAGE

Exit 2. Unknown command, unknown option or invalid arguments. The fix names
the closest command or option when there is one; run
`tureen <command> --help`.

### E_VERIFICATION

Exit 6. An evidence bundle is invalid or incomplete. Use the `ev_` ID from
the test result.

### E_VITE_MISSING

Exit 4. `frontend.devServer` is `vite` but `node_modules/.bin/vite` is
missing. Run `npm install`.

### E_WORKER

Exit 1. A build worker request failed. The message has the cause.
