# 0009. Runtime store, release origin and asset pack formats

- Status: **Accepted** (2026-12-10)
- Date: 2026-12-10

## Context

Phase 5 makes three formats public at once: the layout of the global store,
the layout of a release origin that the CLI downloads from, and the asset
pack that `tureen build` places next to the runtime. Projects record runtime
hashes in `tureen.lock`, mirrors copy the origin layout, and packaged apps
carry the pack, so changing any of them later breaks existing projects,
mirrors or apps. The design goals are in
[RUNTIME_DISTRIBUTION](../core/RUNTIME_DISTRIBUTION.md); experiment E7
chose zstd level 19 per file
([results](../../experiments/phase1/e7/RESULTS.md)); experiment E9 and
[ADR 0005](0005-cli-language.md) chose a C++ CLI with OpenSSL, BLAKE3 and
zstd.

## Options considered

1. **Signature format.** minisign (Ed25519, simple text files, existing
   tools); signify (no prehash, no trusted comment); Sigstore bundles (needs
   an online transparency log and a larger client); a custom format.
2. **Store addressing.** BLAKE3 content addressing with an index of signed
   manifests; one directory per runtime version; a database file.
3. **Asset pack.** zip (well known, but has per-entry headers, timestamps,
   a central directory at the end and many ambiguous fields); tar (no
   index, sequential); a small indexed format of our own.

## Decision

1. **Signatures are minisign files** over the manifest bytes. The CLI
   verifies prehashed (`ED`) and legacy (`Ed`) signatures and the global
   signature over the trusted comment with OpenSSL's Ed25519; it implements
   no cryptographic primitive itself. Public keys are pinned at build time.
2. **The store is content addressed with BLAKE3**:
   `store/b3/<2 hex>/<64 hex>` blobs, read-only, and
   `index/<name>/<version>/<target>/<profile>/<flavor>.json` holding the
   signed manifest byte for byte with its `.minisig`. `tureen.lock` records
   the BLAKE3 hash of each manifest (`lockfileVersion` 1).
3. **A release origin** is a directory tree, served over HTTPS or read
   locally: `v<version>/<name>-<target>-<profile>-<flavor>.json`, its
   `.minisig`, and `v<version>/<blake3>[.zst]` per file. Any static host or
   mirror works because trust comes from the signature.
4. **The asset pack (`.tpak`, format 1)** is little-endian: magic
   `TUREENPK`, format, entry count, manifest length and the `tureen.json`
   bytes; then entries sorted by path (path length and path, encoding
   0 = stored or 1 = zstd, offset, stored size, size, BLAKE3 of the
   uncompressed bytes); then the data. Paths are relative, use `/`, and
   reject `.`, `..`, backslashes, colons and control characters. The
   parser is fuzzed (`fuzz_pack`).
5. The lockfile (`lockfileVersion`) and the pack (format) carry a version
   number, and readers reject versions they do not know. Runtime manifests
   have no format field yet; a field added later must default to the
   current layout.

## Consequences

- Downloads, imports and `tureen cache verify` share one verification path,
  and a store can be audited offline.
- The pack is about 60 lines to parse and has no timestamps, so builds are
  reproducible; it cannot be opened with standard archive tools (a
  `tureen` subcommand to list it is future work).
- Key rotation needs a signed key list; until it exists, changing the
  release key needs a new CLI build. This is documented as
  **not implemented**.
- Sigstore-style transparency and provenance can be added next to the
  minisign files without changing the store.
