# Agent Protocol, CLI for Agents and MCP

Status: **Draft** (Phase 0). Targets MCP specification revision
**2026-07-28** (current at the snapshot date), with backward compatibility for
2025-11-25 clients. Research: [AUTOMATION_LANDSCAPE](../research/AUTOMATION_LANDSCAPE.md).

## Principles

1. **One protocol, three surfaces.** The daemon exposes a single dev protocol.
   CLI `--json`, MCP tools and the inspector are thin views over it, generated
   from the operation registry.
2. **Agents are users, not superusers.** Same roles, same confirmations, same
   audit log ([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#agents)).
3. **Explicit handles.** Sessions, devices, app instances, windows and element
   refs are IDs passed as arguments. No hidden per-connection state (this also
   matches MCP 2026-07-28, which has no protocol sessions).
4. **Cheap by default.** Small tool count, compact outputs, filters and
   pagination; screenshots only when asked.
5. **Evidence over assertions.** Every action can return what changed (events,
   console errors, snapshot diff) so the agent can verify its effect.

## Entities and IDs

| Entity | ID prefix | Obtained from |
|---|---|---|
| Project | path | `tureen info` |
| Session | `s_` | `session.start`, `session.list` |
| Device | `dev_` | `devices.list` |
| App instance | `app_` | `app.launch`, `session.get` |
| Window | `win_` | `app.windows` |
| Element ref | `e<number>` (valid for one snapshot generation) | `ui.snapshot` |
| Checkpoint | `cp_` | `state.checkpoint` |
| Evidence bundle | `ev_` | `test.run`, `evidence.collect` |

Element refs carry a snapshot generation (`gen`). Using a ref from an older
generation returns `E_STALE_REF` with the current generation, unless the
element can be re-identified unambiguously (same role, name and path), in
which case the action proceeds and reports `reidentified: true`.

## Snapshot format

Accessibility-first, inspired by the pattern that works in existing tools
(accessibility tree with refs, small action set, screenshot fallback):

```yaml
gen: 14
window: win_main
url: tureen://app/settings
tree:
  - main:
    - heading "Settings" [level=1]
    - textbox "Display name" [ref=e3] value="Ada"
    - checkbox "Sync" [ref=e4] checked
    - button "Save" [ref=e5]
    - alert "Saved" [ref=e6]
```

Options: `scope` (ref or selector), `depth`, `mode` (`ax`, `dom`, `ax+dom`),
`boxes` (bounding boxes), `find` (text/regex search returning only matches).

Native surfaces ([NATIVE_SURFACES](../core/NATIVE_SURFACES.md)) are not DOM
nodes. The dev-runtime contract is implemented for the experimental
presentation-only slice: `ui.snapshot`/`ui.find`/`ui.waitFor` include a
`surfaces` list (id, clipped rect, visibility, pixel size, z, hasFrame) and
`visualMasks` rects; `ui.screenshot` returns `incomplete: true` with
`surfaces` and `visualMasks` whenever surfaces are present and never returns
an unflagged WebView-only PNG. Evidence bundles record
`screenshotIncomplete`, `surfaces` and `visualMasks`. Apps still provide a
DOM placeholder over the rect for semantics and input; `ui.act` targets that
DOM placeholder. Dev-only frame capture is a later follow-up under existing
redaction rules. No production platform backend presents yet (macOS S0a
failed public-API transparency; Linux/Windows spikes pending).

## Operations exposed to agents

Grouped; each is a registry operation with input/output JSON Schemas.

| Group | Operations |
|---|---|
| Project | `project.info`, `project.doctor`, `project.build`, `project.migrateReport` |
| Session | `session.start`, `session.stop`, `session.list`, `session.events` (cursor-based) |
| Devices | `devices.list`, `devices.install`, `app.launch`, `app.stop`, `app.windows` |
| UI | `ui.snapshot`, `ui.find`, `ui.act` (click, type, press, scroll, select, hover, drag), `ui.screenshot`, `ui.waitFor` |
| Logs | `logs.query` (console, runtime, IPC, permission; filters, cursor) |
| Code | `dev.eval` (dev only, `interact`), `dev.call` (registry op) |
| Updates | `dev.updates` (live-reload history), `dev.reload` (level 2/3) |
| State | `state.checkpoint`, `state.restore`, `state.list` |
| Tests | `test.run`, `test.list`, `evidence.get` |
| Security | `permissions.explain`, `audit.query` |

Each `ui.act` result includes: `ok`, `gen` (new snapshot generation),
`events` since the action (navigation, console errors, IPC errors, permission
denials), and optionally a compact snapshot diff.

## CLI for agents

Agents that prefer shells use the same operations:

```sh
tureen snapshot --session s_1 --window win_main --json
tureen act click e5 --session s_1 --json
tureen logs --session s_1 --since cursor:8812 --level error --json
```

The CLI is often cheaper than MCP for agents (no tool schemas in context).
Both are first-class. `tureen schema ops` prints all operation schemas for
agents that want to discover capabilities without MCP.

## MCP server

### Transport

| Transport | Command | Default |
|---|---|---|
| stdio | `tureen mcp serve --stdio` | Yes |
| Streamable HTTP | `tureen mcp serve --http 127.0.0.1:0` | Opt-in, loopback only, bearer token from `tureen mcp token`, `Host`/`Origin` checks |

Per the specification, stdio does not use the HTTP authorization flow; it
inherits the user's local identity. Remote HTTP exposure with OAuth is not
planned for the first version.

### Protocol behavior (2026-07-28)

- No `initialize` handshake; the server answers `server/discover` and
  validates the `protocolVersion` carried in each request's `_meta`.
- The server never initiates requests. Long operations (builds, test runs)
  use the Tasks extension where the client supports it, otherwise return an
  ID to poll with a status tool.
- When human confirmation is needed (destructive or `sign`/`admin`
  operations), the tool returns an `input_required` result describing the
  confirmation; the operation proceeds only after the confirmation is given
  **on the host** (not by the agent echoing a value).
- Tool list is deterministic and identical across connections.
- Results include `structuredContent` matching `outputSchema` and a short text
  copy for clients that ignore structured content.
- Backward compatibility: detect 2025-11-25 clients (`initialize` request) and
  serve them with the older session semantics mapped onto explicit IDs.

### Tool set

The MCP surface is a **curated subset** of the registry to keep context small
(27 direct tools, with a schema budget below 8k estimated tokens). Names use `tureen_<group>_<verb>`, e.g.
`tureen_ui_snapshot`, `tureen_ui_act`, `tureen_logs_query`. Everything else is
reachable via `tureen_call` with an operation name, which is itself
permission-checked.

Resources (read-only): `tureen://docs/<topic>`, `tureen://schema/<op>`,
`tureen://session/<id>/events`.

## Event fidelity

Agents need to know whether an observed state is complete:

- Every event stream has a cursor and reports `dropped` counts when buffers
  overflowed.
- Console messages include source-mapped locations.
- IPC events include the operation, duration and error code, with arguments
  redacted by default (`--unredacted` requires `inspect` role and is
  audited).

## Device locks

- `interact` operations require holding the device-session lock
  (`session.lock`, auto-acquired by the first interacting client, released on
  idle timeout of 60 s or explicitly).
- Other clients get `E_DEVICE_LOCKED` with the holder's label and may observe
  read-only.

## Error codes (agent-relevant)

`E_STALE_REF`, `E_NOT_FOUND`, `E_TIMEOUT`, `E_DEVICE_LOCKED`,
`E_DEVICE_OFFLINE`, `E_PERMISSION_DENIED`, `E_ROLE_REQUIRED`,
`E_CONFIRMATION_REQUIRED`, `E_UNSUPPORTED`, `E_PROTOCOL_VERSION`.

## Implementation status (Phase 4)

Phase 4 ships the core of this protocol for local desktop sessions on Linux
([results](../../runtime/RESULTS.md#phase-4)). Differences from the design
above:

| Area | Phase 4 behavior |
|---|---|
| Sessions | Each `tureen dev` process is the daemon of its session and listens on a user-only Unix socket, or a user-only named pipe on Windows ([daemon](../product/DEVELOPER_EXPERIENCE.md#daemon), [IPC](../core/IPC.md#local-dev-transport)). There is no shared daemon yet. |
| Windows | Identified by their `tureen.json` label (`main`), not by `win_` IDs. |
| Snapshot | Mode `ax` only; options `find`, `depth` and `scope`. No `boxes`, no `dom` mode. |
| `ui.act` | `click`, `type`, `select`, `press`, `hover`, `focus`, `scroll`. `drag` is **not implemented**. The result has `ok`, `gen`, `reidentified` and the warnings and errors logged during the action, with a log cursor. Stale refs follow the rules above. |
| Operations | `session.info`, `session.stop`, `app.windows`, `ui.snapshot`, `ui.act`, `ui.screenshot`, `logs.query`, `dev.eval`, `dev.call`, `dev.updates`, `dev.reload`. `ui.find`, `ui.waitFor`, state, tests, evidence and audit are Phase 8. |
| `dev.call` | Runs `__tureen.invoke` in the window, so the window's capabilities apply exactly as to the app's own code. |
| MCP versions | `initialize` with protocol versions 2025-11-25, 2025-06-18, 2025-03-26 and 2024-11-05. The 2026-07-28 behavior above (`server/discover`, no handshake, `_meta` versions) is **not implemented**. |
| MCP tools | 14 tools: `tureen_project_info`, `tureen_project_doctor`, `tureen_dev_start`, `tureen_dev_stop`, `tureen_session_list`, `tureen_ui_snapshot`, `tureen_ui_act`, `tureen_ui_screenshot`, `tureen_logs_query`, `tureen_dev_updates`, `tureen_dev_reload`, `tureen_dev_eval`, `tureen_call`, `tureen_permissions_explain`. Results carry `structuredContent` and a text copy; screenshots are `image` content. No resources, no `outputSchema`, no confirmations (no tool needs one yet). |
| Roles, locks, audit | **Not implemented**: every local client of the user's socket may interact. The socket's directory is mode 0700 (on Windows the pipe's DACL grants only the user), so only the user's processes can connect. |
| Platforms | Linux **VERIFIED**; macOS **UNVERIFIED**; Windows **not implemented**. |

A scripted agent task (create, run, snapshot, click, inject a bug, find it in
the logs, fix it, verify) passes through the CLI and through MCP
(`runtime/ci/agent_task.py`). It is scripted, so it shows the interface is
sufficient; it does not measure how a model plans. Testing with independent
MCP clients is part of Phase 8.

## Acceptance criteria (Phase 8)

Local test and evidence tools: `tureen_test_list`, `tureen_test_run`,
`tureen_evidence_collect` and `tureen_evidence_get`. The [runner
guide](../../docs/guides/testing.md) specifies the CLI result and file formats.
Test runs own fresh sessions; evidence reads use project and bundle ID, not
a live window.

- A scripted agent completes: create app → dev → snapshot → act → read logs
  → fix a deliberately broken button → test passes, using only MCP; same with
  only the CLI.
- Tool list fits in under 8k tokens of schema.
- Works against at least two independent MCP clients.

## Local Phase 8 interface

The stdio client can use per-request
[version metadata](https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning)
and [discovery](https://modelcontextprotocol.io/specification/2026-07-28/server/discover),
or the legacy initialization handshake. The scripted client uses discovery.
The Linux `mcpclients` stage tests the legacy handshake with the official
[Python SDK](https://pypi.org/project/mcp/2.3.0/) and
[Go SDK](https://github.com/modelcontextprotocol/go-sdk/tree/v1.9.1).
Each starts a separate stdio server, lists tools and checks the structured
`tureen_session_list` result. The SDKs are build-time test dependencies only.

For the scripted repair task, each client creates a vanilla project. The
fixture breaks its Increment handler before the dev session starts. The
client must find the error in the log, observe the scaffold's
`increments the counter` case fail, repair the module with `dev.edit` and
pass the same case in a fresh test session. Only fixture setup writes the
fault directly; neither client needs a shell tool for the repair.

**VERIFIED on Linux:** [CLI trace](../../runtime/results/linux/agent-task-cli.json),
[MCP trace](../../runtime/results/linux/agent-task-mcp.json), [four test and
evidence tools](../../runtime/results/linux/agenttests.txt), [schema size
estimate](../../runtime/results/linux/mcp-schema-budget.json) and [two SDK
clients](../../runtime/results/linux/mcp-clients.json). The client result
records the revision each SDK actually negotiated; it does not establish
2026-07-28 support in either SDK.

Use `tureen schema ops --json` for the input schemas. Use
`tureen agent <operation> '<JSON object>' --json` for the same dev operation
without MCP. For example:

```sh
tureen agent ui.waitFor '{"find":"Saved","timeoutMs":3000}' --session s_1 --json
tureen session unlock s_1 --json
```

The direct tool list preserves Phase 4 names and exposes 27 tools, including
`tureen_inspector_query` and the four test and evidence tools. Use
`tureen_call` for the remaining dev operations or native registry calls.
Native calls still run under the window's capabilities. The schema budget
test uses the entire compact UTF-8 JSON `tools/list` result, including
annotations and output schemas, and estimates tokens as ceil(bytes / 4).
This is a reproducible approximation, not a tokenizer measurement.

- The session host serializes interaction leases. A lease lasts 60 seconds
  from the last interaction; observations do not renew it. Releasing another
  client's lease fails. A stdio process has its own identity. CLI calls
  share their parent process identity unless the caller sets
  `TUREEN_LOCK_OWNER` and an optional display-only `TUREEN_LOCK_LABEL`.
  This coordinates clients of the same OS user; it does not authenticate
  mutually hostile processes. `audit.query` records the decision and
  operation, not the arguments or lock identity.
- `devices.install` copies a static dev app's manifest and dedicated
  frontend directory to a private local install. Pass the returned
  `project` to `app.launch`. The copy excludes dotfiles and rejects
  links, special files, more than 4096 entries, or more than 64 MiB of
  assets. This is not remote device installation.
- `state.checkpoint` takes a JS module basename in a direct frontend
  subdirectory. `state.restore` takes the returned session-local
  checkpoint ID. The host stores up to 32 modules of at most 256 KiB each.
  `dev.edit` replaces a unique literal in a module using an atomic rename.
  Neither operation captures cookies, credentials or app data.
- `test.run`, `test.list` and `evidence.get` adapt the test runner's JSON
  commands. The test runner and the migration reporter must be linked into
  the CLI for their respective operations. No agent confirmation can grant
  remote install or signing rights. The Tasks extension, remote installs
  and the HTTP transport are not implemented by this stdio layer.
