// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {existsSync} from 'node:fs';
import {mkdtemp, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {registerHooks} from 'node:module';
import {dirname, resolve} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {RenderV2FrameClient} from '../../apps/desktop/src/lib/renderV2FrameClient.ts';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const engineDir = resolve(repoRoot, 'packages/desktop-core/src/engine');
const electronDir = resolve(repoRoot, 'apps/desktop/electron');
const contractsDir = resolve(repoRoot, 'packages/contracts');
const tsFor = (base, specifier) => resolve(base, `${specifier.slice(2, -3)}.ts`);
registerHooks({
  resolve(specifier, context, nextResolve) {
    const special = new Map([
      ['@captraw/contracts/render-v2', resolve(repoRoot, 'packages/contracts/render-v2.ts')],
      ['@captraw/contracts', resolve(repoRoot, 'packages/contracts/index.ts')],
      ['@captraw/desktop-core/engine', resolve(engineDir, 'index.ts')],
    ]);
    if (special.has(specifier)) {
      const target = special.get(specifier);
      if (existsSync(target)) return {url: pathToFileURL(target).href, shortCircuit: true};
    }
    if (specifier.startsWith('./') && specifier.endsWith('.js') && context.parentURL) {
      for (const directory of [engineDir, electronDir, contractsDir]) {
        if (context.parentURL.startsWith(pathToFileURL(directory).href)) {
          const target = tsFor(directory, specifier);
          if (existsSync(target)) return {url: pathToFileURL(target).href, shortCircuit: true};
        }
      }
    }
    return nextResolve(specifier, context);
  },
});
const {createFileLeaseRead, createRenderV2Bridge} = await import(
  '../../apps/desktop/electron/render-v2-bridge.ts');

const SESSION = 'session-frame-client-1';
const SIZE = 16 * 8 * 4;
const pattern = fill => new Uint8Array(SIZE).fill(fill);

test('frame client consumes real bridge publish events, lease bytes and ack lifecycle', async t => {
  const root = await mkdtemp(resolve(tmpdir(), 'captraw-frame-client-'));
  t.after(() => rm(root, {recursive: true, force: true}));
  await writeFile(resolve(root, 'lease-fit-1.bin'), pattern(3));
  await writeFile(resolve(root, 'lease-detail-1.bin'), pattern(5));
  const listeners = new Set();
  const published = [];
  const bridge = await createRenderV2Bridge({
    binary: process.execPath,
    args: [resolve(repoRoot, 'tests/support/fake-render-v2-engine.mjs')],
    leaseDir: root,
    onPublished: event => {
      published.push(event);
      for (const listener of [...listeners]) listener(event);
    },
  });
  t.after(async () => {
    listeners.clear();
    await bridge.engine.terminate().catch(() => {});
  });
  const api = {
    async status() { return {available: true, leases: bridge.host.registeredCount()}; },
    submitIntent: intent => bridge.host.submitIntent(intent),
    onEvent(listener) { listeners.add(listener); return () => listeners.delete(listener); },
    ackLease: lease => bridge.host.ackLease(lease),
  };
  const client = new RenderV2FrameClient(api, url => bridge.host.handle(url));
  const fit = await client.request({
    sessionId: SESSION, generation: 1, adjustments: {exposure: 0.25},
    view: {kind: 'fit'}, displayColorSpace: 'srgb',
  });
  assert.equal(fit.leases.length, 1);
  assert.equal(fit.leases[0].lease.leaseId, 'lease-fit-1');
  assert.deepEqual(fit.leases[0].bytes, pattern(3));
  assert.equal(bridge.host.hasLease('lease-fit-1'), true);
  assert.equal((await bridge.host.handle(
    `captraw://lease/${encodeURIComponent('lease-fit-1')}`)).status, 200);
  await client.acknowledge(fit);
  assert.equal(bridge.host.hasLease('lease-fit-1'), false);
  assert.equal((await bridge.host.handle('captraw://lease/lease-fit-1')).status, 404);
  const detail = await client.request({
    sessionId: SESSION, generation: 1, adjustments: {exposure: 0.25},
    view: {kind: 'detail', x: 4, y: 6, width: 16, height: 8}, displayColorSpace: 'srgb',
  });
  assert.equal(detail.leases[0].lease.leaseId, 'lease-detail-1');
  assert.deepEqual(detail.leases[0].bytes, pattern(5));
  assert.equal(published.length, 2);
  await client.acknowledge(detail);
  assert.equal(bridge.host.hasLease('lease-detail-1'), false);
  assert.equal(bridge.host.registeredCount(), 0);
  client.dispose();
  assert.equal(listeners.size, 0);
});
