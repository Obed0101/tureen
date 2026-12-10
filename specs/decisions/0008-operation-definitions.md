# 0008. Operation definition format and generators

- Status: **Accepted** (2026-12-10)
- Date: 2026-12-10

## Context

Every operation must be defined once; native validators, the TypeScript
SDK, reference docs and the CLI and MCP schemas are generated from that
definition ([API_DESIGN](../core/API_DESIGN.md#operation-definitions)). The
API design left the format open between a JSON Schema subset and
declarations in the core language. The runtime is hardened C++
([ADR 0004](0004-runtime-language.md)), the CLI too
([ADR 0005](0005-cli-language.md)), and apps do not compile the runtime
([ADR 0003](0003-prebuilt-runtime-host.md)).

## Options considered

1. **JSON files with a small schema subset**, read by a generator written in
   C++ that reuses the runtime's fuzzed JSON parser.
2. **C++ declarations** (macros or `constexpr` tables) that a generator
   extracts. Ties the format to C++ parsing or to a compiled extractor per
   target; plugin authors in other languages could not use it.
3. **Full JSON Schema** with an existing validator library. Adds a
   dependency and features (`$ref`, `oneOf`, formats) that make native
   validation harder to audit.
4. **TypeScript as the source**, generating C++ from types. Needs Node in
   the runtime build and loses constraints that types cannot express.

## Decision

1. Operations are defined in **JSON files**, one per module, in
   `runtime/ops/<module>.json`. The schema subset supports `string`,
   `integer`, `number`, `boolean`, `bytes`, `object` (with `properties` and
   `required`), `array` (with `items`), `enum`, `minimum`, `maximum`,
   `maxLength`, `maxItems` and `format` (`tureen-path`, `url`,
   `app-url`, `window-label`, `event-name`). Bytes are not a parameter
   type: operations that take bytes declare `body: true` and receive them on
   the byte channel ([IPC](../core/IPC.md#phase-2-implementation)). Unknown keys are errors.
2. Each operation declares `op`, `summary`, `params`, `result`,
   `permission`, optional `scope` (`name`, `kind` of `path`, `url` or
   `value`, the parameter it reads, and whether an allow rule is
   `required`), `platforms`, `blocking`, `body`, `since` and `stability`.
   Each module file also lists its permissions with a description.
3. **`tureen-opgen`**, a small C++ host tool built with the runtime,
   generates:
   - `runtime/src/generated/ops.cpp`: a static table of operation specs
     that a data-driven validator in the core interprets (no generated
     validation code per operation);
   - `sdk/api/src/<module>.ts`: typed functions for `@tureen/api`;
   - `docs/reference/<module>.md` and `docs/reference/README.md`;
   - `docs/reference/operations.json`: one JSON Schema per operation, the
     input for CLI `--json` schemas and MCP tool schemas.
4. Generated files are **committed**. CI regenerates them and fails on any
   difference, so cross-builds and SDK users need no generator.
5. Third-party plugins use the same JSON format; their tables are loaded
   from the plugin at runtime ([PLUGIN_SYSTEM](../core/PLUGIN_SYSTEM.md)).

## Consequences

- One parser for definitions, manifests and IPC messages; the generator
  inherits its fuzzing.
- The validator is generic code plus data, so a new operation adds no
  native code paths to audit beyond its handler.
- Constraints that the subset cannot express (for example cross-field
  rules) stay in handlers and are documented in the operation summary.
- Committed generated files make reviews larger; the drift check keeps
  them honest.
