# Run your first app on Linux

Start in a Linux desktop session with WebKitGTK, a `tureen` CLI on PATH and a
matching `tureen-dev-runtime` executable beside it. For a source build on
a disposable builder, see the [runtime build instructions](../../runtime/README.md#build).
No public download service or Node.js server is needed for this template.

```sh
tureen create notes --template vanilla
cd notes
tureen doctor
tureen dev
```

The template creates a window labeled `main`, serves `web/index.html` and
grants app and OS reads in `tureen.json`. Edit `web/style.css` with the
session running to see a style update. From a second terminal in the
project, run `tureen snapshot` to inspect the window. Stop the foreground
session with Ctrl+C.

Next: [configure a window](configuration.md), [grant an operation](security.md),
[build an archive](packaging.md) or [ship updates](updates.md). If the
window does not open, start with [troubleshooting](troubleshooting.md).
