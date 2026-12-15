# Guide for Coding Agents

Instructions for automated coding agents (and humans using them) contributing
to this repository. Human contributors should read
[CONTRIBUTING.md](CONTRIBUTING.md); everything there applies to agents too.

## Project state

- Phases 0, 1 and 3 are complete, and Phases 2, 4, 5, 6 and 8 are complete on
  Linux. Phases 7, 9 and 10 are implemented; their acceptance gates need
  devices, a Mac, an external audit or a signed release
  ([runtime results](runtime/RESULTS.md)). Runtime code lives in `runtime/`,
  the CLI in `cli/`, the TypeScript SDK in `sdk/api/`.
- Sidecar native extensions (ADR 0017, [guide](docs/guides/native-extensions.md))
  are implemented for milestones 1 and 2 on Linux (package model, lockfile
  v2, `.tpak` format 2, POSIX supervisor, generated TypeScript bindings,
  C++ helper and example, JS-to-native input streams). Windows and macOS
  hosted runners pass supervisor, staging and fake-signer checks (M3);
  Windows WebView2 also passes the packaged plugin self-test. The macOS
  WKWebView M2 upload engine and real Apple notarization are **UNVERIFIED**;
  the media-scale benchmark (M4) has not been run.
- Operation definitions live in `runtime/ops/`. Never edit generated files
  (`runtime/src/generated/`, `sdk/api/src/` except `core.ts`,
  `docs/reference/`); change the definitions and run the `generate` target.
  Do not add code for a phase that has not started
  ([IMPLEMENTATION_PLAN](specs/IMPLEMENTATION_PLAN.md)).
- Throwaway prototypes for Phase 1 live only in `experiments/` and follow
  [experiments/phase1/README.md](experiments/phase1/README.md).
- Do not install toolchains or run builds to "verify" specs; experiments and
  runtime builds run on CI or disposable build machines
  (`runtime/ci/linux.sh`, `runtime/ci/windows-cross.sh`).

## Writing specs

- English, plain and precise. Short sentences, active voice.
- Mark evidence: **VERIFIED**, **REPORTED**, **UNVERIFIED**. Distinguish
  **impossible**, **hard**, **not implemented** and **no evidence**.
- Never claim Tureen is faster, smaller or safer than another project without
  linking a benchmark report produced under
  [BENCHMARK_METHODOLOGY](specs/BENCHMARK_METHODOLOGY.md).
- Cite primary sources with links; add new sources to
  [RESEARCH_SOURCES](specs/research/RESEARCH_SOURCES.md).
- Link to other specs with relative paths and existing anchors. Run the docs
  checks before submitting.
- Decisions that are expensive to reverse need an ADR in `specs/decisions/`.

## Content rules

- No personal data, credentials, tokens, private hostnames, absolute paths
  from a local machine, or references to private conversations or accounts.
- No content copied from projects with incompatible licenses. Quote briefly
  and link instead.
- `scripts/check-public-content.sh` must pass. Keep any list of private
  terms outside the repository and pass it with `TUREEN_PRIVATE_TERMS`.

## Commits and pull requests

- Conventional Commits with scopes (see CONTRIBUTING), signed off
  (`git commit -s`).
- One topic per pull request; explain the change and its evidence.
- Disclose substantial AI assistance in the PR description; the human
  submitting the PR is responsible for the content and the DCO sign-off.

## Checks to run

```sh
scripts/check-public-content.sh   # TUREEN_PRIVATE_TERMS=<file>, --history
python3 scripts/check-links.py
npx --yes markdownlint-cli2 "**/*.md"
```

## Security-sensitive areas

Changes to [SECURITY_MODEL](specs/security/SECURITY_MODEL.md),
[DEVELOPMENT_SECURITY](specs/security/DEVELOPMENT_SECURITY.md),
[IPC](specs/core/IPC.md) or pairing require a maintainer review focused on
security. Never design custom cryptography; reference standard protocols.
