// Run with Node 22.13+ (native TypeScript transform). No network or app files.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import test from 'node:test';

function source(path, from, to) {
  const code = readFileSync(new URL(path, import.meta.url), 'utf8').replace(from, to);
  return 'data:text/javascript;base64,' + Buffer.from(stripTypeScriptTypes(code, { mode: 'transform' })).toString('base64');
}
const sdk = source('../../sdk/api/src/updater.ts', '"./core.js"',
  '"data:text/javascript,export const {invoke,listen}=globalThis.testBridge"');
const shim = source('../../cli/shims/tauri/src/plugin-updater.ts',
  'import { updater } from "@tureen/api";', `import * as updater from "${sdk}";`);

test('checked updater reports verified deltas, cleans up and never finishes on failure', async () => {
  let listener;
  let available = false, reject = false;
  globalThis.testBridge = {
    listen(name, fn) {
      assert.equal(name, 'updater.progress');
      listener = fn;
      return () => { listener = undefined; };
    },
    async invoke(op, args) {
      if (op === 'updater.check') return { available, version: '2.0.0', currentVersion: '1.0.0', manifestId: 'abc', totalBytes: 10 };
      assert.equal(op, 'updater.installChecked');
      assert.deepEqual(args, { manifestId: 'abc' });
      if (reject) throw new Error('manifest changed');
      listener({ manifestId: 'other', verifiedBytes: 8 });
      for (const verifiedBytes of [4, 4, 10]) listener({ manifestId: 'abc', verifiedBytes });
      return { version: '2.0.0', restartRequired: true };
    },
  };
  const { check } = await import(shim);
  assert.equal(await check(), null);
  available = true;
  const update = await check();
  assert.equal(update.currentVersion, '1.0.0');
  const events = [];
  await update.downloadAndInstall(e => events.push(e));
  assert.deepEqual(events, [
    { event: 'Started', data: { contentLength: 10 } },
    { event: 'Progress', data: { chunkLength: 4 } },
    { event: 'Progress', data: { chunkLength: 6 } },
    { event: 'Finished' },
  ]);
  assert.equal(listener, undefined);
  await assert.rejects(update.install(), /Check for updates/);
  reject = true;
  const stale = await check();
  events.length = 0;
  await assert.rejects(stale.downloadAndInstall(e => events.push(e)), /manifest changed/);
  assert.equal(listener, undefined);
  assert.deepEqual(events.map(e => e.event), ['Started']);
  await assert.rejects(stale.download(), /unsupported/);
  await stale.close();
  await assert.rejects(stale.install(), /Check for updates/);
});
