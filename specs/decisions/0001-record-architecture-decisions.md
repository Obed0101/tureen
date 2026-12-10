# 0001. Record architecture decisions

- Status: Accepted
- Date: 2026-12-08

## Context

Tureen makes several decisions that are expensive to reverse (runtime
language, IPC design, security model, protocol formats). Contributors and
users need to know what was decided, why, and what evidence supported it.

## Decision

Record significant decisions as Architecture Decision Records in
`specs/decisions/`, numbered sequentially, using this format:

```markdown
# NNNN. Title

- Status: Proposed | Accepted | Rejected | Superseded by NNNN
- Date: YYYY-MM-DD

## Context
## Options considered
## Decision
## Consequences
## Evidence
```

- An ADR is proposed through a pull request and accepted by maintainer
  consensus ([GOVERNANCE](../../GOVERNANCE.md)).
- Accepted ADRs are not edited except for status changes and links; a new
  ADR supersedes an old one.
- Decisions that depend on measurements must link the benchmark or
  experiment report in the Evidence section.

## Consequences

- Decision history is reviewable in the repository.
- Specs link to ADRs instead of repeating rationale.
