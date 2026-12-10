# Governance

## Current model

Tureen is an early-stage project maintained by a small group of maintainers.
Decisions are made by maintainer consensus; when consensus is not reached, the
lead maintainer decides and records the rationale.

As the contributor base grows, this document will move to a model with
working groups (runtime, CLI and tooling, SDK, security, documentation) and a
documented path from contributor to reviewer to maintainer.

## Decision records

Architecture decisions that are expensive to reverse are recorded as
Architecture Decision Records in [specs/decisions/](specs/decisions/). An ADR is
required for:

- choosing or replacing an implementation language or major dependency,
- any change to the stable plugin C ABI or the IPC wire protocol,
- any change to the permission model,
- adding a component that runs in production builds,
- adding a background process or network listener.

Proposals start as an issue labeled `rfc`, become a pull request adding an ADR
with status `Proposed`, and are merged as `Accepted` or `Rejected`.

## Roles

| Role | Can |
|---|---|
| Contributor | Open issues, discussions and pull requests |
| Reviewer | Approve pull requests in an area they own (see `.github/CODEOWNERS`) |
| Maintainer | Merge, cut releases, triage security reports, accept ADRs |

## Releases

Release process and versioning are defined in
[specs/IMPLEMENTATION_PLAN.md](specs/IMPLEMENTATION_PLAN.md#release-engineering).

## Contact

- Questions and ideas: GitHub Discussions.
- Bugs and test results: GitHub issues, with the matching issue form.
- Security reports: GitHub private vulnerability reporting (see
  [SECURITY.md](SECURITY.md)). Never a public issue.
- Code of Conduct reports: GitHub's private content reports. Open the
  `...` menu of the comment, issue, pull request or discussion and choose
  **Report content**, then **Report to repository admins**. Only the
  maintainers see the report. For conduct outside a specific post, report
  any post by the person involved and describe the incident there.
