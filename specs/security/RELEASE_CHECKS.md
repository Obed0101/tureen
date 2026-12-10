# Release verification procedure

A `v*` tag starts the [release workflow](../../.github/workflows/release.yml).
Protect tag creation and configure the repository variable
`RELEASE_PUBLIC_KEY` with the minisign public key line, not a secret key.
The tag must match the version compiled into the artifact. The Linux
distribution tests generate an unrelated ephemeral verification key.
The CLI built with that test key is never collected for distribution.

The build jobs have no identity-token or attestation write permission.
They verify and upload selected files. A separate job downloads those
files without checking out or running project code, then attests their
digests. Consumers must verify the attestation against the expected
repository, tag and workflow identity. Provenance is not a replacement for
runtime manifest signatures. This workflow does not publish a release.

The Linux job also uploads an unsigned candidate: a runtime origin for the
`minimal` and `full` profiles, the deliverables, `SHA256SUMS`, draft notes
and the list of files to sign. Before that, the supply stage signs the same
layout with a throwaway key, imports it with a CLI that trusts only that
key, and checks that a manifest altered after signing returns
`E_SIGNATURE`. Maintainers sign the real candidate offline; see
[releasing](../../docs/guides/releasing.md). A later job adds the Windows
CLI to that candidate and renders draft installers and package manifests.
The renderer refuses a signed `SHA256SUMS` that does not verify, and marks
output from an unsigned candidate as a draft. The Linux `install` stage
tests the installers against a candidate signed with the throwaway key;
see [installing](../../docs/guides/installing.md).

## Evidence and limits

- The release build graph must exclude dev, MCP, pairing and device sources. The pack verifier
  decompresses each asset under a size budget before checking its hash and
  prohibited bridge or credential markers. Linux and Windows PALs check
  the effective inspection setting before loading app content.
- The binary check searches narrow dev bridge, session, MCP, private-key
  and listener markers in ASCII and UTF-16. A dev binary is the positive
  control. Absence of markers is not proof of absence of secrets.
- On Linux, the offline build test supplies only a signed dev runtime. It
  requires `E_NOT_IN_STORE` and no output package. Both the minimal and full
  packaged apps must reject the three tested dev calls with `E_UNSUPPORTED`.
  The process-tree sample rejects network and Unix listeners except Xvfb's
  display sockets. Sampling can miss short-lived sockets. The developer CLI
  contains MCP intentionally; its SBOM is separate from the runtime.
- The Windows cross-build checks release PE images and runs non-WebView
  tests in Wine. WebView inspection and process-tree behavior on native
  Windows need separate evidence. Cross-build results do not establish
  them. No macOS artifacts are produced by this workflow.
- For each selected image and reference app archive, the SBOM records a
  SHA-256 subject digest. Build-declared dependencies, system package
  versions, binary imports and module profile describe the native runtime.
  A platform DLL import does not establish the installed OS DLL version.
  This inventory does not resolve arbitrary third-party frontend lockfiles.
- The Linux supply check hashes each shipped subject again with `sha256sum`.
  It checks both sidecars against those bytes and compares their module
  lists to the handlers registered by each built runtime (`--list-modules`).
- The Linux updater consumes a trial before launch. Its first window must
  finish loading a successful app-origin main resource within 15 seconds.
  Only then does the launcher replace the current-slot pointer. A failed
  or stalled first load starts the previous slot during the same launch.
  Readiness does not promise that later app logic will succeed.
- The plugin compatibility test loads a C++ echo plugin built with a frozen
  v1 header into a host built with the current SDK. It checks the entry
  symbol, short and extended host tables, and the completion callback.
- Fuzzer input stays in the parser process. The nightly job runs each
  sanitizer-instrumented harness for ten minutes; a time limit is not
  evidence of exhaustive coverage. Check the job's actual result.
- **UNVERIFIED:** the release workflow itself until maintainers run it for a
  protected release tag. See the [external audit brief](AUDIT_SCOPE.md).
