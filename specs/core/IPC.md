# IPC: WebView ↔ Runtime Communication

Status: **Implemented in Phase 2** for Linux (**VERIFIED**: tests, sanitizers,
fuzzing and app self-tests in [runtime/RESULTS.md](../../runtime/RESULTS.md)).
The Windows and macOS transports are written but their status differs; see
[Phase 2 implementation](#phase-2-implementation). Sections below that
describe something the implementation does differently say so.

## Goals

| Goal | Requirement |
|---|---|
| Correctness | Every request gets exactly one terminal outcome: result, error, cancellation or timeout |
| Security | No message is dispatched before the policy engine authorizes it for the sending window and origin |
| Low latency | Small calls do one native round trip with no intermediate HTTP stack |
| Binary data | Bytes cross the bridge without base64 |
| Streaming | Large or continuous data flows in chunks with backpressure |
| Cancellation | `AbortSignal` in JS cancels native work |
| Bounded resources | Size limits, in-flight limits and timeouts are enforced natively |
| Simplicity | No mechanism is added for microbenchmark wins alone |

Non-goals: a general RPC framework, cross-process object references, shared
mutable JS objects.

## Message model

Five message kinds:

| Kind | Direction | Purpose |
|---|---|---|
| `call` | JS → native | Invoke an operation, carries `id`, `op`, `args` |
| `result` | native → JS | Success or structured error for `id` |
| `cancel` | JS → native | Abort `id` |
| `event` | both | Fire-and-forget named event with payload |
| `chunk` / `credit` | both | Stream data and flow-control credits for a stream id |

Envelope (logical; encoding depends on the transport):

```ts
type Envelope =
  | { k: "call"; id: number; op: string; args: unknown; timeoutMs?: number }
  | { k: "result"; id: number; ok: true; value: unknown }
  | { k: "result"; id: number; ok: false; error: { code: string; message: string; details?: unknown } }
  | { k: "cancel"; id: number }
  | { k: "event"; name: string; payload: unknown }
  | { k: "chunk"; stream: number; seq: number; last: boolean }   // bytes travel out of band
  | { k: "credit"; stream: number; n: number };
```

- `id` is a per-window counter. The native side rejects reused in-flight ids.
- `op` is a registry name such as `fs.readFile`. The registry maps it to a
  validator, a permission, and a handler.
- Errors use stable codes (`E_PERMISSION_DENIED`, `E_INVALID_ARGUMENT`,
  `E_NOT_FOUND`, `E_UNSUPPORTED`, `E_CANCELLED`, `E_TIMEOUT`, `E_LIMIT`,
  `E_INTERNAL`). See [API_DESIGN](API_DESIGN.md#errors).

## Transports per platform

The bridge uses the most direct mechanism each engine offers. Two channels per
window: a **message channel** for small structured messages and a **byte
channel** for binary payloads and streams.

| Platform | Message channel (JS → native) | Native → JS | Byte channel |
|---|---|---|---|
| macOS / iOS (WKWebView) | `WKScriptMessageHandlerWithReply` (promise-based reply) | reply promise; `evaluateJavaScript` / `callAsyncJavaScript` for events | `WKURLSchemeHandler` on the app scheme: `fetch` with `ArrayBuffer` body and streamed response |
| Windows (WebView2) | `chrome.webview.postMessage` → `WebMessageReceived` | `PostWebMessageAsJson` | Custom scheme registration + `WebResourceRequested`; evaluate `CoreWebView2SharedBuffer` for zero-copy large buffers |
| Linux (WebKitGTK) | Script message handler (with reply where the installed WebKitGTK supports it, fallback to id-correlated reply) | `webkit_web_view_evaluate_javascript` | `webkit_web_context_register_uri_scheme` handler |
| Android (system WebView) | `WebViewCompat.addWebMessageListener` (origin-restricted) | `JavaScriptReplyProxy.postMessage` | `WebMessage` array buffers where supported; `shouldInterceptRequest` for downloads (request bodies are not exposed, so uploads cannot use it) |

Open questions to verify with prototypes (E5):

- Minimum WebKitGTK version for reply-capable message handlers and for reading
  request bodies in custom scheme handlers.
- Whether WebView2 custom-scheme request bodies and `SharedBuffer` beat
  `postMessage` for 64 KiB – 16 MiB payloads.
- Android `ArrayBuffer` web message support per WebView version.

### Why not localhost HTTP or WebSocket in production

- Any local process can connect to a localhost port; preventing that requires
  tokens and origin checks that the native channels give for free.
- Port binding fails under some sandboxes and enterprise policies.
- Extra parsing layers add latency and code size.

The dev runtime does use a loopback proxy for live reload, where it is
required by Vite's HMR WebSocket; see [LIVE_RELOAD](../devloop/LIVE_RELOAD.md).

## Serialization

- Default: **JSON** on the message channel. The engine's native `JSON.parse`
  and `JSON.stringify` are fast and do not ship extra JS. The native side uses
  a streaming, allocation-bounded JSON parser with depth and size limits.
- Binary: raw bytes on the byte channel. In JS: `ArrayBuffer`, `Uint8Array`,
  `Blob`, `ReadableStream`.
- Alternatives (CBOR, MessagePack, custom binary) are evaluated in E6 and only
  adopted if they beat JSON by a meaningful margin for realistic payloads
  after counting the JS decoder size and parse cost.

## Streams and backpressure

```mermaid
sequenceDiagram
  participant JS
  participant RT as Runtime
  JS->>RT: call fs.readStream {path} (id=7)
  RT-->>JS: result {stream: 3}
  JS->>RT: credit {stream:3, n:4}
  RT-->>JS: chunk seq 0..3 (bytes via byte channel)
  JS->>RT: credit {stream:3, n:2}
  RT-->>JS: chunk seq 4..5, last=true
```

- Credit-based: the producer never sends more chunks than granted. Default
  window 4 × 64 KiB, configurable per operation within global limits.
- JS side exposes `ReadableStream` / `WritableStream`; credits follow the
  stream's internal queue.
- Native → JS event floods (for example progress events) are coalesced when
  the receiving queue is full; operations declare whether events are
  lossless or coalescible.

## Cancellation and timeouts

- JS: every SDK call accepts `{ signal?: AbortSignal, timeoutMs?: number }`.
  Abort sends `cancel`; the promise rejects with `E_CANCELLED` immediately.
- Native: handlers receive a cancellation token. Blocking work polls it or
  uses cancellable I/O. A late result for a cancelled id is dropped.
- Defaults: 30 s timeout for calls, no timeout for streams (idle timeout
  instead), both configurable per operation.
- Window close or navigation cancels every in-flight call of that window.

## Limits (defaults, configurable in the manifest)

| Limit | Default |
|---|---|
| Message size on the message channel | 1 MiB |
| Single binary payload | 256 MiB |
| In-flight calls per window | 1024 |
| Open streams per window | 64 |
| JSON depth | 64 |
| Event rate before coalescing | 1000/s per event name |

Exceeding a limit returns `E_LIMIT`; it never crashes or blocks the runtime.

## High-frequency communication

For telemetry-like flows (sensor data, audio meters, game loops):

- Batch events per animation frame on the native side.
- Prefer streams over many small calls.
- Measure p50/p95/p99 under 1 kHz and 10 kHz event rates in E6.

## Comparison targets

The benchmark suite measures Tureen's IPC against Tauri v2 (`invoke`,
raw payload requests, Channels), Electron (`ipcRenderer.invoke`,
`MessagePort`), Saucer, Wails and Neutralinojs with identical payload sets
(empty, 1 KiB JSON, 64 KiB JSON, 1 MiB binary, 16 MiB binary, 10k events/s).
Methodology: [BENCHMARK_METHODOLOGY](../BENCHMARK_METHODOLOGY.md#ipc).

## Phase 2 implementation

The runtime in [`runtime/`](../../runtime/README.md) implements this design
with these concrete choices.

| Topic | Implementation |
|---|---|
| Message channel, Linux | WebKitGTK script message handler with reply (`postMessage` resolves with the native reply). **VERIFIED** on WebKitGTK 2.54. |
| Message channel, macOS | `WKScriptMessageHandlerWithReply`. **UNVERIFIED**: no macOS host. |
| Message channel, Windows | `chrome.webview.postMessage("<n>:<json>")`; the reply is posted back with `PostWebMessageAsString` and correlated by `n`. |
| Native → JS events | `evaluate_javascript` calling a non-writable `window.__tureen_recv`. |
| Byte channel | Custom scheme `tureen://app/`. Windows maps it to `https://tureen.localhost/` because WebView2 custom schemes are not secure contexts for every feature. |
| Binary JS → native | `POST /__tureen/call?env=<envelope>` with the body as bytes, up to 256 MiB. The response is raw bytes with `x-tureen-ok: 1` or a JSON error envelope. In `tureen dev` with a Vite `devUrl` origin, the bridge targets the token-protected loopback dev server (`/<token>/__tureen/call`, `/upload`, `/stream/*`) with an `X-Tureen-Window-Token` header and CORS preflight support instead of the page origin. The header carries an unguessable per-window token injected into that window's init script; missing or unknown tokens get 403 and never fall back to another window. |
| Streams native → JS | Pull model. The page requests `GET /__tureen/stream/<sid>/<seq>?ack=<n>`; `n` is the credit acknowledgement. Requests outside the window of 4 chunks after the acknowledgement get 429, repeated chunks 409, chunks past the end 404. `GET /__tureen/stream/<sid>/close` ends the stream. |
| Streams JS → native | Pull-driven uploads (M2): the runtime sends `upload-pull` messages through `window.__tureen_recv`, and the page POSTs one bounded chunk per demand to `/__tureen/upload?call=<id>&port=<name>&seq=<n>&last=<0 or 1>`. The runtime checks the outstanding pull, sequence and size, maps sidecar credits to pulls, maps page abort/error to `upload-error`/`upload-abort`, and cancels the page source on sidecar close. **VERIFIED** on Linux WebKitGTK; Windows WebView2 and macOS WKWebView desktop engine checks are **UNVERIFIED**. The one-shot `body` POST path remains for `body: true` operations. |
| Origin check | Messages are accepted only from `tureen://app`. WebKitGTK reports the origin of the top-level document, not of the sending frame, so foreign subframes are kept out by the CSP (`default-src 'self'`, which also covers frames) and the navigation allow-list, not by the origin check. |
| Navigation | Only `tureen://app/`, `about:blank` and `about:srcdoc`. A new document cancels every call and stream of the window. |
| Assets | GET and HEAD only, with CSP, `X-Content-Type-Options: nosniff`, `Cross-Origin-Resource-Policy`, `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy`. WebView2 differs ([results](../../runtime/RESULTS.md#windows-native-hosted-runner)): with COOP or COEP the page loses `chrome.webview` and the injected scripts, so Windows sends neither header and pages are not cross-origin isolated; HTML responses also carry the CSP in a `<meta>` element; the CSP blocks frames and remote fetches there but not `eval` or `new Function` (cause unknown), so an injected script removes those and string timers before page scripts run. That script narrows the gap; it is not engine-level enforcement. |
| Events | Coalesced above 1000/s per name, keeping the latest payload; `lossless` events skip coalescing. |
| JSON | Bounded parser from Phase 1 E2; the writer escapes U+2028 and U+2029. |
| Policy hook | Every call passes an authorizer before dispatch. Phase 3 replaces the default (allow registered operations) with the policy engine. |

Measured on Linux (WebKitGTK 2.54.3, 4 vCPU builder): see the
[Phase 2 IPC benchmark report](../../benchmarks/results/2026-12-10-ipc-phase2.md).
WebKitGTK keeps `performance.now()` at 1 ms resolution even when the page is
cross-origin isolated, so sub-millisecond latencies there are measured in
batches or on the native clock.

Open questions answered by the implementation:

- Reply-capable message handlers and request bodies in custom scheme handlers
  work on the WebKitGTK 2.54 builder (**VERIFIED**). The minimum version is
  set to 2.40 in the build and is **UNVERIFIED** below 2.54.
- WebView2 `SharedBuffer` and Android web messages: **no evidence** yet.

## Local dev transport

`tureen dev` and the agent commands talk to a dev session over a local
channel that carries the same NDJSON messages on every platform
([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#phase-4-implementation)).
The dev runtime is a client of the same channel. Neither side listens on
TCP; only the dev server (Vite) listens on `127.0.0.1`.

| Platform | Endpoint | Access control |
| --- | --- | --- |
| Linux, macOS | Unix socket in `$XDG_RUNTIME_DIR/tureen` or `$TMPDIR/tureen-<uid>` | The directory must be owned by the user with mode 0700; the socket is created with mode 0600. |
| Windows | Named pipe `\\.\pipe\tureen-<user SID>-<session id>`; the description file lives in `%LOCALAPPDATA%\tureen\sessions` | See below. |

Windows details (what is verified is in the
[results](../../runtime/RESULTS.md#windows-dev-loop)):

- The pipe's security descriptor has a protected DACL with one entry that
  grants the current user's SID access (`D:P(A;;GA;;;<SID>)`). No other
  account, group or the anonymous logon is granted access.
- The pipe is created with `FILE_FLAG_FIRST_PIPE_INSTANCE`, so the CLI
  fails if another process already owns the name, and with
  `PIPE_REJECT_REMOTE_CLIENTS`, so SMB clients are refused.
- Clients open the pipe with `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION`,
  so the server cannot impersonate them, and check with
  `GetNamedPipeServerProcessId` that the server is the expected process: the
  session's recorded pid for the CLI, the parent process for the dev
  runtime.
- The session directory gets the same kind of protected DACL (inherited by
  its files) and is refused if it is a reparse point.
- The dev runtime still authenticates with the random per-session token
  (128 bits from `BCryptGenRandom`), passed in its environment.
- The CLI starts the dev runtime and Vite in a job object with
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and passes only the handles it
  names (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`).

These are standard Windows access-control mechanisms
([named pipe security](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-security-and-access-rights),
[CreateNamedPipe](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createnamedpipea));
there is no custom cryptography. As on POSIX, any process of the same user
can control a session: roles are **not implemented**.

## Fuzzing and tests

- The envelope decoder, JSON parser, argument validators and stream state
  machine are fuzzed continuously (coverage-guided where the toolchain
  supports it).
- Property tests: every call ends in exactly one terminal state; cancellation
  never leaks handles; limits hold under adversarial input.
