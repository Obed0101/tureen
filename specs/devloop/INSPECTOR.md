# Inspector

Status: **Draft** (Phase 0). The inspector is an **optional** component: a
web UI served on loopback by the daemon, opened with `tureen inspect`. It
consumes the same dev protocol as the CLI and MCP; it has no private APIs.

## Why another inspector

Platform DevTools already exist (Safari Web Inspector, Edge DevTools, Chrome
`chrome://inspect`, WebKitGTK inspector). They remain available in dev builds
and Tureen does not replace them. They lack:

- one tool for every platform and device at once,
- native-side visibility: IPC calls, permission decisions, plugin calls,
  runtime events, update levels,
- structured output an agent can consume,
- remote access through the paired channel (Safari's inspector is Mac-only;
  iOS inspection from other hosts is fragile, see
  [AUTOMATION_LANDSCAPE](../research/AUTOMATION_LANDSCAPE.md#3-inspection-protocols-per-platform)).

## Panels

| Panel | Content | Source | Pri |
|---|---|---|---|
| Sessions & devices | Devices, app instances, windows, connection health | Daemon | P1 |
| Elements | DOM tree and accessibility tree with stable refs, computed role/name, bounding boxes | Dev bridge (JS side) | P1 |
| Console | Console messages with source-mapped locations, filters by device | Dev bridge | P1 |
| IPC | Every call: operation, args (redacted), result/error, duration, stream credits | Runtime | P1 |
| Permissions | Decision trace per call: window, origin, matched capability, scope rule, allow/deny | Runtime | P1 |
| Network | Requests made by the page (fetch/XHR interception in the bridge) and native `http` module | Bridge + runtime | P2 |
| Performance | Startup phases, memory, frame timing where the engine exposes it | Runtime + bridge | P2 |
| Updates | Live-reload history: level, reason, files, per-device timing | Daemon | P1 |
| Storage | `store`, localStorage, IndexedDB summaries; app data dir listing (sandboxed) | Bridge + runtime | P2 |
| Screens | Live screenshots per device, side by side | Runtime | P2 |
| Timeline | Correlated view of all events with a shared clock | Daemon | P2 |

## Data flow

```mermaid
flowchart LR
  subgraph Device
    R["Dev runtime"] --- B["Dev bridge (JS)"]
  end
  R <-- "paired channel / local IPC" --> D["Daemon"]
  D --> CLI["CLI --json"]
  D --> MCP["MCP adapter"]
  D --> UI["Inspector UI (loopback, token)"]
```

- The daemon buffers recent events per session (ring buffer, default 10k
  events or 50 MB) so the inspector and agents can query history.
- Clocks: each device reports monotonic timestamps; the daemon estimates
  offsets during the handshake and exposes both raw and aligned times.

## Opening native DevTools

`tureen inspect --native --device <id>` opens the platform's own DevTools
where possible:

| Platform | Mechanism |
|---|---|
| Windows | `OpenDevToolsWindow` on the WebView2 instance |
| macOS / iOS | Sets `isInspectable` in dev builds; user opens Safari Web Inspector |
| Android | `setWebContentsDebuggingEnabled(true)` in dev builds; `chrome://inspect` |
| Linux | WebKitGTK developer extras / inspector window |

All of these are enabled only in dev runtimes; release verification checks
that they are off ([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#release-verification)).

## Security

- Served on `127.0.0.1` with a random port and a token passed in the URL
  fragment; `Host` and `Origin` checks against DNS rebinding.
- Requires `inspect` role for the session; `interact` for actions triggered
  from the UI.
- Redaction rules apply to everything displayed.

## Size budget

The inspector UI is a static bundle downloaded into the store on first use
(target under 2 MB compressed). Not installed with the CLI.

## Local desktop implementation

Start the app with `tureen dev`. From the project directory, run
`tureen inspect` and open the private URL it prints. For a detached session
or a different directory, pass `--session` or `--project`. The URL grants
read access until the session stops. Do not paste it in bug reports. The UI
removes the fragment from browser history after loading; open the original
URL again to reconnect after a browser reload.

Three adapters call the session's **same read-only operation**,
`inspector.query`:

- CLI: `tureen inspect permissions --window main --json`.
- MCP stdio: `tureen_inspector_query` with
  `{"panel":"permissions","window":"main"}`.
- Browser: `GET /api/permissions?window=main` with the session's inspector
  bearer in the Authorization header. Static files contain no session data.

| Panel ID | Data and limits |
|---|---|
| `sessions` | Current local device, session, app, live runtime windows and sizes. |
| `elements` | DOM hierarchy (depth), bridge-computed accessibility roles and names, rectangles in CSS pixels. Up to 512 elements and 64 levels. Document-local inspection refs survive refresh while the element lives; these are not CLI action refs. No form values or private subtrees. |
| `console` | Console, runtime and dev-server messages, severity, window and source. For flat v3 sibling `.js.map` files under the frontend root, `original` is the source basename, line and column. The generated location stays available. No fetching remote maps, index maps or inline maps. |
| `ipc` | Native call ID, operation, window, origin, monotonic timestamp, duration in microseconds, result status or error code, permission decision. Argument and result payloads are never recorded. Stream reads report their stream, chunk, acknowledgement and credit window. |
| `permissions` | Active capability configuration (including session grants) and the dispatch policy's decisions. Each decision identifies the permission, reason, matching capability and scope rule when available. A later module denial is separate from the initial decision. Picked paths are withheld. |
| `updates` | Update level, reason, changed files, latency, device timing and outcome. |
| `events` | Inbound and outbound runtime event names and directions, without payloads or inspector protocol traffic. |
| `storage` | Local storage key count, IndexedDB database count where exposed, default native store key count under the selected window's existing permission. No values, database contents or filesystem traversal. |
| `performance` | Document age, DOM ready and load timing, sampled frame interval and JS heap bytes where exposed. Unavailable measurements are null, not zero. |

History panels return `entries`, the next inclusive `cursor` and `dropped`.
Pass the cursor as `since`; the default limit is 100, maximum 200. IPC,
events and decisions share one sequence and a bounded history (10,000 events
or 50 MiB of serialized metadata). Their drop count covers overwritten
sequence numbers before filtering. Update history holds 1,000 changes.
Window filters select a page for elements, storage and performance; they
filter records for console, IPC, events and decisions. Capability
configuration describes the whole app.

The optional UI assets live in `inspector/` beside the Linux CLI; no package
manager, frontend build or first-use download is needed. Only the existing
user-only socket can activate the inspector or retrieve its random 256-bit
token. The HTTP listener starts on demand on IPv4 loopback, checks Host and
any supplied Origin, and cannot forward arbitrary operations. The browser
cannot interact with the app. There is no new release-runtime listener.
Remote devices, cross-device clock alignment, native DevTools launch and
on-demand asset distribution are **not implemented** here.

To reproduce the local integration check on a disposable Linux builder, run
`STAGES=inspector bash runtime/ci/linux.sh`. It exercises the runtime unit
tests, CLI and MCP data queries, HTTP access controls and a separate
WebKitGTK view under Xvfb. The inspector uses
[libsoup's loopback server](https://libsoup.gnome.org/libsoup-3.0/method.Server.listen_local.html)
and reads flat [source maps](https://tc39.es/ecma426/).
