// SPDX-License-Identifier: GPL-3.0-or-later
// Source integration tests for Electron main's optional v2 engine bridge.
import test from 'node:test';
import assert from 'node:assert/strict';
import {existsSync} from 'node:fs';
import {mkdtemp, mkdir, readFile, rm, symlink, unlink, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {registerHooks} from 'node:module';
import {dirname, resolve} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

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
const {RenderV2LeaseReadError, leaseProtocolUrlV2} = await import(
  '../../packages/desktop-core/src/engine/render-v2-lease.ts');

const FAKE_ENGINE = resolve(repoRoot, 'tests/support/fake-render-v2-engine.mjs');
const SESSION = 'session-bridge-1';
const SIZE = 16 * 8 * 4;
const pattern = fill => new Uint8Array(SIZE).fill(fill);
const intent = (kind, generation) => ({
  sessionId: SESSION, generation, adjustments: {exposure: 0.25},
  view: kind === 'fit' ? {kind: 'fit'} : {kind: 'detail', x: 4, y: 6, width: 16, height: 8},
  displayColorSpace: 'srgb',
});
const until = async (predicate, label, timeoutMs = 3000) => {
  const deadline = Date.now() + timeoutMs;
  while (!predicate()) {
    if (Date.now() > deadline) throw new Error(`timeout waiting for ${label}`);
    await new Promise(resolvePromise => setTimeout(resolvePromise, 5));
  }
};

test('file lease reader returns bytes and rejects traversal, missing, directory and symlink', async t => {
  const root = await mkdtemp(joinPath(tmpdir(), 'captraw-bridge-leases-'));
  const outside = await mkdtemp(joinPath(tmpdir(), 'captraw-bridge-outside-'));
  t.after(() => Promise.all([
    rm(root, {recursive: true, force: true}), rm(outside, {recursive: true, force: true}),
  ]));
  await writeFile(joinPath(root, 'lease-fit-1.bin'), pattern(7));
  await mkdir(joinPath(root, 'dir.bin'));
  const read = await createFileLeaseRead(root);
  assert.deepEqual(await read('lease-fit-1'), pattern(7));
  for (const id of ['missing', 'dir', '', '.', '..', '../x', 'a/b', 'a\\b', 'C:x']) {
    await assert.rejects(read(id), error =>
      error instanceof RenderV2LeaseReadError && error.code === 'lease_not_found', String(id));
  }
  const outsideFile = joinPath(outside, 'secret.bin');
  await writeFile(outsideFile, pattern(9));
  try {
    await symlink(outsideFile, joinPath(root, 'link.bin'), 'file');
    await assert.rejects(read('link'), error =>
      error instanceof RenderV2LeaseReadError && error.code === 'lease_not_found');
  } catch (error) {
    if (!['EPERM', 'EACCES', 'ENOTSUP'].includes(error.code)) throw error;
  }
  await assert.rejects(createFileLeaseRead(''), TypeError);
  await assert.rejects(createFileLeaseRead(joinPath(root, 'no-such-dir')));
});

function joinPath(...parts) {
  return resolve(...parts);
}

test('bridge starts fake engine, serves lease files and unregisters after consumer ack', async t => {
  const root = await mkdtemp(joinPath(tmpdir(), 'captraw-bridge-engine-'));
  t.after(() => rm(root, {recursive: true, force: true}));
  await writeFile(joinPath(root, 'lease-fit-1.bin'), pattern(3));
  await writeFile(joinPath(root, 'lease-detail-1.bin'), pattern(5));
  const published = [];
  const bridge = await createRenderV2Bridge({
    binary: process.execPath, args: [FAKE_ENGINE], leaseDir: root,
    onPublished: event => { published.push(event); },
  });
  t.after(async () => { await bridge.engine.terminate().catch(() => {}); });
  assert.equal(bridge.host.closed, false);
  assert.equal(bridge.host.registeredCount(), 0);
  assert.deepEqual(await bridge.host.submitIntent(intent('fit', 1)),
    {sessionId: SESSION, generation: 1, artProfile: ''});
  await until(() => bridge.host.hasLease('lease-fit-1'), 'fit lease registered');
  await until(() => published.length === 1, 'fit publish callback');
  assert.equal(published[0].leases[0].leaseId, 'lease-fit-1');
  assert.equal(bridge.host.hasLease('lease-fit-1'), true);
  const fitUrl = leaseProtocolUrlV2('lease-fit-1');
  const response = await bridge.host.handle(fitUrl);
  assert.equal(response.status, 200);
  assert.deepEqual(new Uint8Array(await response.arrayBuffer()), pattern(3));
  let observed = null;
  assert.equal(await bridge.host.useLease({
    leaseId: 'lease-fit-1', sessionId: SESSION, generation: 1,
    kind: 'fit', role: 'base', x: 0, y: 0, width: 16, height: 8,
    rowBytes: 64, encoding: 'rgba8', colorSpace: 'srgb',
  }, bytes => { observed = bytes.slice(); return 'consumed'; }), 'consumed');
  assert.deepEqual(observed, pattern(3));
  await until(() => !bridge.host.hasLease('lease-fit-1'), 'fit unregistered');
  assert.equal((await bridge.host.handle(fitUrl)).status, 404);

  await bridge.host.submitIntent(intent('detail', 1));
  await until(() => bridge.host.hasLease('lease-detail-1'), 'detail registered');
  await until(() => published.length === 2, 'detail publish callback');
  const detail = await bridge.host.handle(leaseProtocolUrlV2('lease-detail-1'));
  assert.deepEqual(new Uint8Array(await detail.arrayBuffer()), pattern(5));
  assert.equal((await bridge.host.ackLease(published[1].leases[0])).acknowledged, true);
  assert.equal(bridge.host.hasLease('lease-detail-1'), false);
  assert.equal((await bridge.host.handle(leaseProtocolUrlV2('lease-detail-1'))).status, 404);

  await bridge.host.submitIntent(intent('fit', 2));
  await until(() => bridge.host.hasLease('lease-fit-2'), 'generation2 registered');
  await writeFile(joinPath(root, 'lease-fit-2.bin'), new Uint8Array(SIZE - 1));
  const short = await bridge.host.handle(leaseProtocolUrlV2('lease-fit-2'));
  assert.equal(short.status, 502);
  assert.equal(short.headers.get('x-captraw-lease-error'), 'lease_io_error');
  await unlink(joinPath(root, 'lease-fit-2.bin'));
  const missing = await bridge.host.handle(leaseProtocolUrlV2('lease-fit-2'));
  assert.equal(missing.status, 404);
  assert.equal(missing.headers.get('x-captraw-lease-error'), 'lease_not_found');
  await bridge.close();
  assert.equal(bridge.host.closed, true);
  assert.equal(bridge.engine.alive, false);
});

test('bridge rejects malformed options and cleans spawned engine on host failure', async t => {
  await assert.rejects(createRenderV2Bridge(null), TypeError);
  await assert.rejects(createRenderV2Bridge({binary: '', leaseDir: 'x'}), TypeError);
  await assert.rejects(createRenderV2Bridge({binary: 'x', leaseDir: ''}), TypeError);
  await assert.rejects(createRenderV2Bridge({binary: 'x', leaseDir: 'x', args: ['bad', 3]}));
});
