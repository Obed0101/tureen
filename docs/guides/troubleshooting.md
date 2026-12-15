# Troubleshoot by failure stage

| Symptom | First check | Next action |
|---|---|---|
| Dev exits with `E_CONFIG` | Run `tureen doctor` in the project. Read the field named in the error. | Fix unknown or duplicate keys. For a static frontend, verify that `frontend.root` exists relative to the project. |
| `E_RUNTIME_MISSING` | Run `tureen info`; check which dev runtime is available. | Put the matching dev runtime beside the CLI or point `TUREEN_DEV_RUNTIME` at it. |
| Window fails to start | Check the display and the project with `tureen doctor`. | Run `tureen dev` in the foreground to capture startup errors. |
| Page looks stale | In a running project, inspect `tureen updates` and `tureen logs`. | Use `tureen reload --level 2` for pages. Restart the dev session after changing module settings. |
| Operation denied | Compare the calling window and arguments with `tureen permissions explain`. | Check permission, origin, scope allows and matching denies before adding a grant. |
| Operation returns `E_UNSUPPORTED` | Check whether the module is in the packaged profile and the platform service is implemented. | A broader permission cannot supply missing code. Windows and macOS desktop services are not implemented. |
| Offline build cannot find a runtime | Check `tureen runtime list` against the target, flavor and profile. | Fetch the matching signed runtime before retrying offline. |
| Signature check fails | Check the origin and the public key pinned into the CLI. | Fix the origin, artifact or trust configuration; do not bypass verification. |
| `E_LOCK_MISMATCH` for a plugin | Run `tureen plugin verify`; compare `tureen.lock` with the plugin package. | Rebuild the sidecar, run `tureen plugin lock`, and check that the locked target exists. Version 1 locks migrate on the next lock. |
| Sidecar fails with `E_PROTOCOL` or `E_PLUGIN_CRASHED` | Read `tureen logs` and `tureen inspect plugins`; run `tureen plugin verify`. | Fix the sidecar handshake, frame format, result schema or crash. A protocol violation quarantines the plugin for the session; a crash restarts with backoff and quarantines after repeated crashes. |
| Input stream upload stalls | Inspect `inputCredits`/`inputChunks` in `tureen inspect ipc` and check that the sidecar grants `stream-credit` after consuming chunks. | Grant one credit per consumed chunk, close the input stream on partial consume, or raise the operation's `streamWindow` within the limit. In `tureen dev` with Vite/devUrl, verify the page origin is a loopback `http://127.0.0.1:<port>` URL so the token-protected loopback dev server handles `/__tureen/*`. |
| `tureen plugin generate` or `lock` rejects a plugin path | Check for symlinks that leave the project or package, unknown keys and duplicate names. | Keep manifests, ops files and target binaries inside their directories and run `tureen doctor`. |

For session selection and diagnostics see the [CLI reference](cli.md).
Every error code is explained in the [error index](errors.md); errors print
a link to their entry. [CLI output and errors](cli-output.md) covers
`tureen doctor`, colors and JSON output.
