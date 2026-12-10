## Summary

<!-- What does this change and why? Link the issue or ADR. -->

Closes #

## Type

- [ ] Specification / documentation
- [ ] Bug fix
- [ ] Feature
- [ ] Performance (include before/after measurements)
- [ ] Build / CI
- [ ] Test result or benchmark evidence

## Checklist

- [ ] Commits are signed off (DCO) and follow Conventional Commits.
- [ ] Tests added or updated, including negative tests for input handling.
- [ ] Docs and specs updated in this pull request.
- [ ] `CHANGELOG.md` updated for user-visible changes.
- [ ] No new dependency, or the dependency is justified (license, size, need).
- [ ] No impact on production binary size, or the impact is measured below.
- [ ] No secrets, personal data, private paths, host names, device or signing
      identifiers, or real user data.
- [ ] `scripts/check-public-content.sh`, `python3 scripts/check-links.py` and
      `npx --yes markdownlint-cli2 "**/*.md"` pass.

## Evidence

<!-- Required for status changes, results and performance claims. -->

- [ ] Every new status is marked **VERIFIED**, **REPORTED** or
      **UNVERIFIED**, and says on which platform and machine.
- [ ] Each **VERIFIED** claim links its raw output (under `runtime/results/`
      or `benchmarks/results/`) and names the commit it ran on.
- [ ] The machine is described: OS and version, hardware or VM, WebView
      and toolchain versions.
- [ ] Comparisons with other projects link a report produced under
      `specs/BENCHMARK_METHODOLOGY.md`; missing
      data is reported as missing.
- [ ] Not applicable: this change makes no status, result or performance
      claim.

## Measurements

<!-- Binary size, startup, memory or IPC numbers if relevant, with the methodology used. -->

## AI assistance

<!-- Say whether a coding agent or other AI tool wrote a substantial part of
this change. You remain responsible for the content and the sign-off. -->
