# External audit scope

**BLOCKED:** no independent auditor or engagement has been assigned. This
document is a brief, not an audit report. Release acceptance requires an
independent report and a retest of every high-severity finding.

Start with the [threat model](SECURITY_MODEL.md) and the
[development boundaries](DEVELOPMENT_SECURITY.md). Treat page content,
IPC frames, paths, manifests, downloads, archives and plugin inputs as
untrusted. Native plugins run with app privileges; they are not a sandbox.

| Boundary | Review questions |
|---|---|
| Page to host | Do origin, frame, schema, capability and path checks precede dispatch, including cancellation and navigation races? |
| Store and updater | Are identity, version, target, signature and payload hashes bound before activation? Inspect symlinks, concurrent installers, failed starts and interrupted writes. |
| Release builder | Can untrusted refs, build scripts or dependencies reach signing identity or change verified bytes before attestation? Check provenance subjects against actual downloads. |
| Dev services | Compare build graphs, symbols and listeners of dev and release packages. Review consent, session expiry, secret redaction and revocation separately. |
| Plugin loader | Check library selection before native initialization, allocator ownership, bounds, lifetime, callback threading and ABI negotiation. |
| Platform layer | Review WebView policy, permission prompts, subprocess inheritance, and inspection settings on each supported OS. Cross compilation is not runtime evidence. |

## Audit package

Maintainers hand the auditor one package per tagged snapshot. Each item
names its source in this repository. Items marked **ready** exist now;
items marked **at tag** are produced by the [release workflow](../../.github/workflows/release.yml)
for the audited tag.

| Item | Source | State |
|---|---|---|
| Tagged snapshot and commit hash | `git rev-parse <tag>`; `transcripts/revision.txt` in the workflow artifacts | at tag |
| Deliverables and their SHA-256 sums | `verified-linux`, `verified-windows` and `unsigned-candidate-<sha>` artifacts; `SHA256SUMS` | at tag |
| Signed runtime manifests | `origin/v<version>/*.json` with `.minisig`, signed per [releasing](../../docs/guides/releasing.md) | at tag |
| Build provenance | `attest` job of the release workflow | at tag |
| SBOMs (CycloneDX and SPDX) | `*.cdx.json`, `*.spdx.json` beside each deliverable; Windows examples in [runtime/results/windows](../../runtime/results/windows/) | ready |
| Schema validation and generated API | `runtime/ops/`, [ops generator](../../runtime/tools/opgen.cpp), `generate` stage of [linux.sh](../../runtime/ci/linux.sh) | ready |
| Unit and integration test logs | [tests-release](../../runtime/results/linux/tests-release.txt), [tests-asan](../../runtime/results/linux/tests-asan.txt) | ready |
| Sanitizer findings | [asan-app-findings](../../runtime/results/linux/asan-app-findings.txt) | ready |
| Fuzzer inventory and last run | [fuzz coverage](../../runtime/fuzz/COVERAGE.md), [fuzz.txt](../../runtime/results/linux/fuzz.txt) | ready |
| Release and supply checks | [supply.txt](../../runtime/results/linux/supply.txt), [dist.txt](../../runtime/results/linux/dist.txt), [RELEASE_CHECKS](RELEASE_CHECKS.md) | ready |
| Listener and dev-service checks | [sockets.txt](../../runtime/results/linux/sockets.txt), [pairing results](../../runtime/results/pairing/) | ready |
| Platform evidence and gaps | [runtime results](../../runtime/RESULTS.md) | ready |
| Test fixtures without credentials | `runtime/tests/`, `runtime/fuzz/corpus/`; checked by [check-public-content](../../scripts/check-public-content.sh) | ready |

Every test key in the package is generated during the run and discarded.
No production signing key, token or device credential is part of it.

## Code map

| Boundary | Start reading |
|---|---|
| Page to host | `runtime/src/core/runtime.cpp`, `policy.cpp`, `manifest.cpp`, `json.cpp`, `read_beneath.h`; PAL schemes in `runtime/src/pal/` |
| Store and updater | `cli/src/store.cpp`, `cli/src/minisign.cpp`, `runtime/src/modules/updater_module.cpp`, `update_slots.h` |
| Release builder | `.github/workflows/release.yml`, `runtime/ci/release_outputs.sh`, `release_prepare.py`, `release_sbom.py`, `verify_binary.py`, `cli/src/release_tool.cpp` |
| Dev services | `cli/src/dev.cpp`, `session.cpp`, `mcp.cpp`, `pair.cpp`, `worker.cpp`, `worker_tls.cpp`, `runtime/src/pairing/` |
| Plugin loader | `runtime/include/tureen/plugin.h`, `runtime/src/pal/windows/pal_win.cpp`, `runtime/tests/plugin/` |
| Platform layer | `runtime/src/pal/linux/`, `windows/`, `macos/`, `android/`, `ios/` |

## Finding record

Record each finding with these fields. Report sensitive details privately
via [SECURITY](../../SECURITY.md), not in a public issue.

| Field | Content |
|---|---|
| ID | Auditor reference |
| Boundary | One row of the scope table |
| Platform | OS, WebView and version |
| Affected commits | First known and fixed commit |
| Severity | Auditor rating with rationale |
| Owner | Maintainer responsible for the fix |
| Remediation | Change and its test |
| Retest | Auditor result and date; required for high severity |
