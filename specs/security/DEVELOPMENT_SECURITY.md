# Development Ecosystem Security

Status: **Draft**. Tureen's development features (device pairing, remote
install, live reload over the network, inspector, automation, MCP, build
workers) are powerful remote-control capabilities. This document defines how
they stay safe and how their absence from production builds is proven.

## Principles

1. **Local first.** Everything works on one machine with no listeners beyond
   loopback.
2. **Explicit consent.** Every device, worker and agent is paired or
   authorized by a human, with visible identity.
3. **Least privilege.** Grants are per project, per application and per role.
4. **Short-lived sessions.** Access expires; long-lived trust is a key, not a
   token in a URL.
5. **Standard cryptography only.** No custom primitives or handshakes.
6. **Nothing in production.** Proven by build-time exclusion and CI checks.

## Roles and permissions

| Role | Allows |
|---|---|
| `observe` | Read logs, screenshots, metrics, app state summaries |
| `inspect` | DOM, accessibility tree, console, network and IPC traces |
| `interact` | Inputs and actions inside the authorized app |
| `install` | Install, update and launch the project's dev builds |
| `build` | Run builds on a worker |
| `transfer` | Upload/download files inside the project sandbox on a worker or device |
| `sign` | Use signing identities on a worker |
| `admin` | Manage pairings, revoke devices, change grants |

Defaults:

- A paired device grants `observe`, `inspect`, `interact`, `install` for **one
  project** to **one host identity**.
- An agent (CLI or MCP) inherits the developer's session but is limited to the
  project in which it runs; `admin` and `sign` always require human
  confirmation.
- The dev bridge can only act inside the Tureen app it is compiled into. It
  cannot read arbitrary files, run commands, or control other apps.

## Identities and pairing

- Each host, device and worker has a long-term ECDSA P-256 TLS identity key
  stored in the OS credential store (Keychain, Credential Manager/DPAPI,
  Secret Service/libsecret, Android Keystore), with a self-signed
  certificate ([ADR 0006](../decisions/0006-pairing-channel.md)).
- **QR pairing**: the QR code contains the host key fingerprint, a one-time
  secret (≥128 bits), candidate addresses and an expiry (default 2 minutes).
  The camera scan is the authenticated out-of-band channel; the device
  completes a handshake pinned to that fingerprint.
- **Code pairing**: a 6–8 digit code entered on the other side needs a
  standard PAKE (SPAKE2 per RFC 9382, or CPace once published as an RFC) to
  resist offline guessing, rate limited to a few attempts per code. It ships
  only when a maintained implementation exists for host and devices; until
  then only QR and USB pairing are offered
  ([ADR 0006](../decisions/0006-pairing-channel.md)).
- After pairing, each connection uses **TLS 1.3 with mutual authentication**;
  each side pins the other's SPKI hash. No CA, no system trust store, no
  TLS 1.2 fallback. Libraries: OpenSSL 3 (CLI, daemon, desktop dev
  runtimes), Network framework (Apple), platform TLS (Android). Noise was
  considered and rejected for lack of maintained, audited C/C++
  implementations. Tureen composes standard protocols and does not design
  its own.
- Both sides display a human-readable identity: host name, user-chosen label,
  project, and key fingerprint words.
- Replay protection is inherent to the handshake (ephemeral keys, nonces);
  application messages carry monotonic sequence numbers per session.
- Sessions expire (default 12 h idle, 7 days absolute); re-authentication uses
  the stored keys without a new QR scan.
- Revocation: `tureen unpair <device>` deletes keys on the host and sends a
  revocation; devices also expose "forget host" in the dev runtime.

## Network exposure

| Component | Listens on | Default |
|---|---|---|
| Session daemon API | Unix domain socket / Windows named pipe, user-only permissions | On demand |
| Vite dev server | Loopback | Never exposed directly to the LAN |
| Device tunnel endpoint | LAN interface, only during `tureen dev --device …` or `tureen pair` | Off otherwise |
| MCP | stdio (child process of the agent) | Streamable HTTP only on loopback with a bearer token, opt-in |
| Inspector UI | Loopback with a random token in the launch URL fragment | On demand |
| Workers | SSH or paired channel | Explicitly configured |

- No component listens on a public interface by default; remote access over
  the Internet uses SSH, WireGuard/Tailscale or an explicitly configured
  self-hosted relay.
- **DNS rebinding**: every HTTP surface checks the `Host` header against an
  allowlist (loopback names only) and requires a token; the Origin header is
  validated for browser-originated requests.
- **Origin control**: the dev runtime only loads the dev server through the
  authenticated tunnel or loopback proxy, never from an arbitrary LAN URL.
- Rate limiting and connection limits on all listeners.

### Phase 4 implementation

What the local dev loop does today (Linux and macOS, and Windows with a
named pipe; [results](../../runtime/RESULTS.md#phase-4)).
It needs the security review by a maintainer that this document requires.

- **Session socket**: each `tureen dev` process listens on a Unix socket in
  `$XDG_RUNTIME_DIR/tureen` or `$TMPDIR/tureen-<uid>`. The directory must
  be a real directory owned by the user with mode 0700 or the CLI refuses
  to use it; the socket is created with mode 0600. On Windows the session
  listens on a named pipe in place of the socket: a protected DACL grants
  only the current user's SID, `FILE_FLAG_FIRST_PIPE_INSTANCE` and
  `PIPE_REJECT_REMOTE_CLIENTS` are set, clients connect at identification
  level and check the server process id, and the session directory under
  `%LOCALAPPDATA%` gets a user-only DACL
  ([IPC](../core/IPC.md#local-dev-transport)). Neither listens on TCP. Any
  process of the same user can control the session: roles are **not
  implemented**.
- **Dev runtime**: connects to the socket as a client and sends a random
  128-bit token read from `/dev/urandom` (`BCryptGenRandom` on Windows); until it does, the session
  ignores runtime messages from that connection. The dev runtime opens no
  listening socket.
- **Dev server**: Vite is started on `127.0.0.1` with a free port and
  `--strictPort`. The dev runtime only accepts an `http` origin on
  `127.0.0.1`, `localhost` or `[::1]` with an explicit port; navigation is
  limited to that origin. Vite's own host checks apply; Tureen adds no proxy
  or token in front of it (the proxy is Phase 7).
- **Dev-only code**: the dev bridge (snapshot, actions, console capture) and
  `dev.eval` exist only in `tureen-dev-runtime`, never in an app runtime.
  `dev.call` runs operations from the page, so the window's capabilities
  apply.
- **Not implemented**: rate and connection limits, the audit log, device
  locks and agent labels.

## Data protection

- Logs, traces, screenshots and evidence are redacted by default: values of
  inputs of type `password`, elements marked `data-tureen-redact`, headers
  such as `Authorization` and `Cookie`, and known token patterns.
- Snapshots and checkpoints never include OS credential stores or files outside
  the project sandbox.
- Evidence directories are git-ignored by default.

## Audit log

The daemon keeps an append-only local log of security events: pairing,
unpairing, grants, installs, signing operations, failed authentications,
agent sessions started/ended. Viewable with `tureen audit` and exportable as
JSON.

## Destructive operations

Uninstalling apps, clearing app data, revoking devices, using signing keys and
deleting artifacts require confirmation. Non-interactive (agent) invocations
must pass `--yes` **and** have the matching role; `sign` and `admin` additionally
require a human confirmation on the host unless a policy file explicitly allows
it for CI.

## Release verification

A release runtime and every app built for release must not contain:

- the dev bridge module or its strings/symbols,
- any listening socket or debugging server,
- MCP server code,
- pairing credentials or host keys,
- remote install or update-from-dev-server code,
- WebView inspection enabled (`isInspectable`, `setWebContentsDebuggingEnabled`,
  `AreDevToolsEnabled`) unless the developer explicitly opts in, with a build
  warning.

Mechanisms:

1. **Compile-time exclusion**: dev features live behind a build option; the
   release build graph does not include their sources.
2. **Binary scan in CI**: release runtimes are scanned for a list of marker
   symbols and strings that only dev code contains; any hit fails the release.
3. **Runtime check in CI**: the release reference app is launched on every
   platform and the test asserts that the process tree opens no listening
   sockets and that dev-only operations return `E_UNSUPPORTED`.
4. **Build manifest**: each runtime ships its module list in its SBOM; the app
   build refuses a `dev` flavor runtime for `--release`.

## Agents

- Agents get the same roles as humans, never more. There is no "agent mode"
  that bypasses checks.
- Agent sessions are labeled (client name reported by MCP or `--agent` flag)
  and shown on the device's dev overlay so a human can see that an automated
  client is connected.
- Device locks prevent two agents from interacting with the same device
  session concurrently; observers can share read-only access.
