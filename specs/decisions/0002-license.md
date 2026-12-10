# 0002. License: MIT OR Apache-2.0

- Status: Accepted
- Date: 2026-12-08

## Context

Tureen is meant to be embedded in commercial and open source applications,
and to interoperate with the Rust and JavaScript ecosystems. Research:
[LICENSING](../research/LICENSING.md).

## Options considered

1. MIT only — simplest; no explicit patent grant.
2. Apache-2.0 only — patent grant; incompatible with GPLv2-only projects.
3. **MIT OR Apache-2.0** — the Rust ecosystem convention, also used by Tauri.
4. Copyleft (MPL-2.0, LGPL) — friction for app authors embedding the runtime.

## Decision

All first-party code, specs and documentation are licensed under **MIT OR
Apache-2.0** at the user's option (SPDX `MIT OR Apache-2.0`). Contributions
are accepted under the same terms (inbound = outbound) with a Developer
Certificate of Origin sign-off; no CLA.

## Consequences

- Users choose the license that fits their project.
- Third-party components must be compatible: permissive licenses may be
  vendored with notices; LGPL system libraries (WebKitGTK, GTK) are linked
  dynamically and never bundled in the runtime.
- Notices are tracked in [THIRD_PARTY_NOTICES](../../THIRD_PARTY_NOTICES.md).
- Brand assets may use a different license (see [BRANDING](../BRANDING.md)).

## Evidence

[LICENSING](../research/LICENSING.md).
