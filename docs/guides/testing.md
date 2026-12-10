# Run WebView tests and inspect failures

The local runner starts a **new static dev runtime for each test**, with its own
home, app data, temporary directory and session socket. It tests the actual app
in the main WebView. Tests are trusted project code; live native calls run with
the app's permissions. Use fixtures, not production accounts or data.

## Write and run a test

Place suites directly in `tests/*.test.js` or `tests/*.test.ts`, next to
`tureen.json`. Example from the [todo suite](../../runtime/apps/todo/tests/items.test.js):

```js
import { test, expect } from "@tureen/test";

test("add a task", async ({ app }) => {
  const win = await app.window("main");
  await expect(win.getByRole("status")).toHaveText("0 left");
  await win.getByLabel("New item").fill("Check the report");
  await win.getByRole("button", {name: "Add"}).click();
  await expect(win.getByRole("status")).toHaveText("1 left");
  await expect(app.ipc).toHaveCalled("store.set");
  await expect(app.permissions).toHaveNoDenials();
});
```

The runner supplies the test API. JavaScript starting with the named import
shown above needs no package install. TypeScript or alternate import syntax
uses an existing TypeScript compiler on PATH with support for `--noCheck`.
The runner does not install a compiler, load a project compiler plugin, or
resolve application packages from a test. Bundle other test dependencies first.

```sh
tureen test --list --json
tureen test --project runtime/apps/todo --json
tureen test --file items.test.js --name "add a task" --json
```

Locators: `getByRole(role, {name})`, `getByLabel(text)`, `getByText(text)`,
`getByTestId(id)`, and `locator(css)`. Click and fill require one visible,
enabled match. Actions wait up to 2.5 seconds for their condition by default;
use `click({timeoutMs: 5000})`, `fill(value, {timeoutMs: 5000})`, or
`toHaveText(text, {timeoutMs: 5000})` to override it. A case has a 60-second
deadline. Dispatch is through the DOM, not native keyboard or pointer input.
Use `app.mock(operation, response)` or a function of the call arguments to
replace a native result in one test. See the [files suite](../../runtime/apps/files/tests/open.test.js).
Use `app.call(op, args)` under the main window's permissions.
`expect(app.file(relativePath)).toHaveContents(text)` reads through the
scoped file API in the app data directory; pass `"temp"` to use the isolated
test temp directory. Register `app.events.watch(name)` before an action and
use `expect(watch).toHaveEmitted()` afterwards.

Exit 0 means all selected cases passed. Exit 10 means at least one failed:
`tests[].evidence` is its project-relative bundle path. A missing suite,
compiler or display is an error, not an empty pass.

## Read an evidence bundle

Start with `summary.json`. It gives the verdict, reason, failing locator,
nearby elements, elapsed time, runtime and a next step. Open the corresponding
entry in `steps.ndjson` and compare the snapshots. No session is needed to read
a bundle. To verify it, use the ID printed in the result:

```sh
tureen evidence get "$evidence_id" --json
tureen evidence collect --session "$session_id" --json
```

| File under `.tureen/evidence/ev_<id>/` | Contents |
|---|---|
| `manifest.json` | Format version and a map from relative file name to SHA-256 of its exact bytes. Written last. Not a signature. |
| `environment.json` | Runtime, engine, platform, viewport and count of discarded IPC entries. No process environment dump. |
| `steps.ndjson` | Actions/assertions, locator, snapshot generation, result and duration for test steps. No filled values. |
| `snapshots/before.json`, `snapshots/after.json` | Bounded semantic DOM projections around the failed step. A collection without a prior step has no before state. |
| `screenshots/failure.png` | Actual WebView PNG after masking. No placeholder if capture fails. |
| `console.ndjson` | Recent console and runtime messages, with timestamps and severity. |
| `ipc.ndjson`, `permissions.ndjson` | Operation names, timing and error codes; the latter selects permission denials. Arguments and response bodies are omitted. |

`summary.json` lists any missing capture explicitly. The runner masks
passwords, marked subtrees (`data-tureen-redact`) and recognizable credential
patterns. It also hides inputs and embedded media for screenshots. Mark
application-specific sensitive content; automatic recognition cannot identify
every secret. Treat bundles as private. The bundle root is owner-only and
git-ignored. On collection, up to eight completed bundles older than 30 days
are moved to the user's Trash where `gio trash` is available. Otherwise they
remain on disk.

## Record and replay

```sh
tureen record --project runtime/apps/todo --file items.test.js --json
tureen replay "$recording_id" --project runtime/apps/todo --json
tureen replay "$recording_id" --project runtime/apps/todo --export > recorded.test.js
```

Alternatively run `tureen record` interactively, use the window and press Enter
in the terminal. Version 1 stores click/fill locators, timing, JSON IPC
arguments and responses or stable errors, completion order, and the final
semantic DOM in `.tureen/recordings/rec_<id>.json`. Unlike evidence, recordings
need the actual responses. Use synthetic data. Private inputs, recognizable
credential patterns, binary IPC and ambiguous locators are not recordable.

Hermetic replay serves the current local frontend, disables network connections
through its content security policy, and does not register native modules.
Unexpected calls, mismatched arguments, unconsumed responses or a different
final DOM fail the replay. No fallback to native execution. It does not freeze
browser clocks or randomness: a visible divergence fails instead of being
reported as deterministic. `--live` explicitly enables real native calls.
Export produces an editable **live** test, not a copy of response bodies.

## CI and scope

`STAGES=agenttests runtime/ci/linux.sh` builds the CLI and dev runtime, runs the
replay-format unit tests, then uses Xvfb for the todo, files and desktop suites.
It records todo once, launches ten independent hermetic replays and compares
their semantic DOM hashes. Negative checks exercise a failed locator, capture
redaction, modified evidence and divergent replay.

**VERIFIED** on Linux: the three example suites passed, the intentional
failure produced a hash-checked bundle with a masked screenshot, and all ten
independent hermetic replays of the todo recording produced the same DOM
digest. See the [Linux stage output](../../runtime/results/linux/agenttests.txt).

Windows and macOS runs are **UNVERIFIED**:
this stage has no session on either OS. Multi-window suites, external dev
servers, binary/stream replay, native system UI inputs, video, checkpoint
restore and visual baseline comparison are **not implemented** by this runner.
