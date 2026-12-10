# Build the documentation on a disposable builder

Run `STAGES=docs runtime/ci/linux.sh` from the checkout on a Linux build
machine with Python 3.10+ and pip. It installs a hash-pinned Markdown wheel
into an isolated build directory, builds the site and checks local links
and fragments. No native compilation, runtime downloads or deployment.

The log prints the output directory. To preview on the builder, serve that
directory with `python3 -m http.server --bind 127.0.0.1 --directory DIR`.
Open the index over HTTP for client-side search. HTML navigation needs no
server-side application. Paths marked “in checkout” refer to repository
material not bundled in the site.

Edit guides in `docs/guides/`. To refresh the CLI synopsis file:

```sh
python3 scripts/docsite/cli_reference.py > docs/guides/cli.md
```

The build rejects stale CLI synopses. API pages and the operation schema
come from the existing operation generator; do not edit them by hand.
