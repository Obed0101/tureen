# Package an app on Linux

Use a distribution-enabled Linux CLI with the public key for your signed
runtime origin pinned at build time. You need a release runtime matching
the version, target and profile; the dev binary is not a substitute.
From the project root, set `TUREEN_RELEASE_ORIGIN` to your signed origin
directory or HTTPS URL, then run:

```sh
tureen runtime fetch --flavor release --target linux-x64 --profile minimal
tureen build --offline --target linux-x64 --profile minimal
```

Use `minimal` for core operations, `standard` for the standard modules
and `full` when optional modules are needed. Fetch and build the same
profile. Keep `tureen.lock` with the project so later builds can use the
locked runtime. Offline mode requires the verified runtime in the store;
it does not restrict network access by your frontend build command.

The CLI runs `frontend.buildCommand` if configured (use `--skip-frontend`
only if assets are ready), packs `frontend.dist` or `frontend.root`, then
places the pack next to the release executable. The default output directory
is `release/`. Extract the Linux archive and launch the executable
alongside its matching `.tpak`.

Linux output is a tar.gz; the other layouts are a Windows zip and a
zipped macOS app. Native execution of those layouts is **UNVERIFIED**
in the [packaging results](../../runtime/RESULTS.md#phase-5). Signing the
runtime manifest is distinct from OS package signing.
Maintainers producing the signed runtime origin follow
[releasing](releasing.md).
