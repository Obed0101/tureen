---
title: "Help wanted: independent security audit"
labels: "help wanted, security"
---

Success criterion 6 for 1.0 is a completed and published independent
security audit. **No audit has been done**
([decision](../../benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md#product-10-decisions)).
The [audit scope](../../specs/security/AUDIT_SCOPE.md) lists the
components, the audit package, a code map and a finding record format.

## Who we are looking for

- An independent auditor or team with experience in native code (C++),
  IPC and WebView security, TLS-based device pairing and software supply
  chains.
- Independence: no commit access and no role in writing the audited code.
- Open source security programs that fund audits of open source projects
  are welcome to get in touch.

## Scope summary

See [AUDIT_SCOPE](../../specs/security/AUDIT_SCOPE.md) for the full list.
It covers the IPC bridge and parsers, the permission engine, the runtime
store and update verification, the development bridge, MCP server and
pairing, and the release pipeline. Threat models:
[SECURITY_MODEL](../../specs/security/SECURITY_MODEL.md) and
[DEVELOPMENT_SECURITY](../../specs/security/DEVELOPMENT_SECURITY.md).

## How to start

Comment on this issue or start a GitHub Discussion to propose an audit.
Do **not** post findings here. Report vulnerabilities privately as
described in [SECURITY.md](../../SECURITY.md).

## Expected evidence

- A published report with the audited commit, scope, method and findings
  by severity, in the [finding record](../../specs/security/AUDIT_SCOPE.md#finding-record)
  format.
- A fix and an independent retest for every high-severity finding, as the
  [scope](../../specs/security/AUDIT_SCOPE.md) requires for release acceptance.

## Where to put it

The report is linked from [SECURITY.md](../../SECURITY.md) and
[RESULTS](../../runtime/RESULTS.md#phase-9) after coordinated disclosure.
Until then, communication stays private.
