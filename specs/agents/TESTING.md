# Testing, Automation and Evidence

Status: **Draft** (Phase 0). Covers the test runner, automation drivers,
record/replay, visual testing, checkpoints and evidence bundles. Operations
are defined in [AGENT_PROTOCOL](AGENT_PROTOCOL.md).

## Test layers

| Layer | Runs where | Tool | Pri |
|---|---|---|---|
| Unit (frontend) | Node/Vitest | User's choice; SDK provides mocks of every operation generated from the registry | P0 |
| Integration (app in a real WebView) | Local dev runtime, headless where the platform allows | `tureen test` | P1 |
| Device | Paired devices, emulators, simulators | `tureen test --devices …` | P1 |
| Visual | Any of the above | `tureen test --visual` | P2 |
| Existing WebDriver suites | Any | WebDriver adapter over the dev bridge | P2 |

## Test API

```ts
import { test, expect } from "@tureen/test";

test("saves settings", async ({ app }) => {
  const win = await app.window("main");
  await win.getByRole("textbox", { name: "Display name" }).fill("Ada");
  await win.getByRole("button", { name: "Save" }).click();
  await expect(win.getByRole("alert")).toHaveText("Saved");
  await expect(app.ipc).toHaveCalled("store.set");
  await expect(app.permissions).toHaveNoDenials();
});
```

- Locators by role/name, label, text, test id; CSS as fallback.
- Auto-waiting with explicit timeouts; no fixed sleeps.
- Native assertions: IPC calls, permission decisions, runtime events, files
  written inside the app sandbox.
- Mocks: any operation can be replaced per test (`app.mock("dialog.open",
  …)`), which makes native dialogs testable.

## Automation drivers

| Driver | Mechanism | Platforms |
|---|---|---|
| Dev bridge (default) | JS-side automation inside the page + native-side hooks; inputs dispatched as trusted events where the engine allows (native input injection otherwise) | All |
| Native input | OS-level input for native UI (menus, dialogs, tray) | macOS (Accessibility API), Windows (UI Automation), Linux X11 (XTest); Wayland limited |
| External | Appium/UiAutomator2/XCUITest via adapters for system UI outside the app | Optional |

Known gaps: JS-dispatched events are not identical to user input (`isTrusted`
is false); the bridge prefers native injection when available and reports
which method was used.

## Evidence bundles

Every failing test, and any `evidence.collect` call, produces a directory:

```text
.tureen/evidence/ev_20261208_101500_saves-settings/
  summary.json        # test, device, runtime, verdict, durations, error
  steps.ndjson        # each action with snapshot gen, result, timings
  snapshots/          # AX/DOM snapshots before/after failing step
  screenshots/        # per step (configurable) and at failure
  console.ndjson
  ipc.ndjson          # redacted
  permissions.ndjson
  video.webm          # optional, where supported
```

- Redaction applies ([DEVELOPMENT_SECURITY](../security/DEVELOPMENT_SECURITY.md#data-protection)).
- Bundles are git-ignored by default and garbage-collected by age.
- `summary.json` is designed for agents: a short failure reason, the failing
  locator, the nearest matching elements, and suggested next steps.

## Record and replay

- `tureen record` captures user actions as locator-based steps (not
  coordinates), plus IPC responses and timing.
- Replay modes: **live** (real runtime, real native calls) or **hermetic**
  (recorded IPC responses replayed as mocks — deterministic, works without
  devices).
- Output can be exported as a test file.

## Visual testing

- Native surfaces ([NATIVE_SURFACES](../core/NATIVE_SURFACES.md),
  experimental first slice) are outside the DOM and the WebView snapshot. The
  v1 hard contract is implemented: whenever surfaces are present,
  `ui.screenshot` returns `incomplete: true` with `surfaces` metadata and
  `visualMasks`; it never returns an unflagged WebView-only PNG. Evidence
  bundles record `screenshotIncomplete`, `surfaces` and `visualMasks`.
  Snapshot results carry the same `surfaces` metadata list (dev runtime only,
  no native pixels); `ui.act` targets the DOM placeholder, and apps must not
  expect native pixels to become DOM nodes. Dev-only frame capture is a later
  follow-up under existing redaction rules.
- Screenshot comparison per engine: baselines stored per target
  (`macos-arm64/webkit`, `windows-x64/webview2`, …) because engines render
  differently.
- Perceptual diff with thresholds and masked regions; dynamic content masked
  by `data-tureen-mask`.
- Cross-engine report: the same page on all connected engines side by side,
  highlighting layout differences (box geometry comparison, not only pixels).

## Checkpoints and time travel

Goal: let humans and agents return the app to a known state quickly.

| Level | What is captured | Restore | Pri |
|---|---|---|---|
| Frontend state | Serializable app state exposed via `@tureen/test` hooks (framework adapters for common stores) | Inject and re-render | P2 |
| Web storage | localStorage, sessionStorage, IndexedDB, cookies of the app origin | Reload with restored storage | P2 |
| App data | Files in the app's data directory (sandbox only) | Restart with restored directory | P2 |
| Module set | Last known good frontend modules (live-reload rollback) | Level-2 reload | P1 |

- Never captures OS credential stores or files outside the app sandbox.
- Checkpoints are local, size-limited and listed with `tureen checkpoint list`.
- "Time travel" in the inspector means stepping through recorded events and
  snapshots of a session; it does not re-execute native side effects.

## CI usage

See the [local test runner guide](../../docs/guides/testing.md) for suite
discovery, commands, evidence verification, recording format and limits.

- `tureen test --json` exit code 10 on failures; evidence path in the result.
- Headless: Linux via a virtual display (Xvfb/weston headless); Windows and
  macOS runners run with a real session (WebViews generally need one).
- Device farms: adapters may be added later; not part of the MVP.

## Acceptance criteria

- Example app suite runs on macOS, Windows and Linux in CI.
- A failing test produces an evidence bundle an agent can act on without
  rerunning the test.
- Hermetic replay of a recorded session is deterministic across 10 runs.
