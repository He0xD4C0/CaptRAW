// SPDX-License-Identifier: GPL-3.0-or-later
// Node source integration test: real fake-v2-engine child process + Shell host.
import test from 'node:test';
import assert from 'node:assert/strict';
import {existsSync} from 'node:fs';
import {registerHooks} from 'node:module';
import {dirname, resolve} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const engineSourceDir = resolve(repoRoot, 'packages/desktop-core/src/engine');
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === '@captraw/contracts/render-v2') {
      return {url: pathToFileURL(resolve(repoRoot, 'packages/contracts/render-v2.ts')).href, shortCircuit: true};
    }
    if (specifier.startsWith('./') && specifier.endsWith('.js') &&
        context.parentURL?.startsWith(pathToFileURL(engineSourceDir).href)) {
      const candidate = resolve(engineSourceDir, `${specifier.slice(2, -3)}.ts`);
      if (existsSync(candidate)) {
        return {url: pathToFileURL(candidate).href, shortCircuit: true};
      }
    }
    return nextResolve(specifier, context);
  },
});

const {RenderV2Engine} = await import('../../packages/desktop-core/src/engine/render-v2-engine.ts');
const {RenderV2ShellHost} = await import('../../packages/desktop-core/src/engine/render-v2-shell-host.ts');
const {RenderV2LeaseReadError, leaseProtocolUrlV2} = await import(
  '../../packages/desktop-core/src/engine/render-v2-lease.ts');

const FAKE_ENGINE = resolve(repoRoot, 'tests/support/fake-render-v2-engine.mjs');
const SESSION = 'session-shell-host-1';
const SIZE = 16 * 8 * 4;
const intent = (kind = 'fit', generation = 1, marker = undefined) => ({
  sessionId: SESSION, generation,
  adjustments: marker === undefined ? {exposure: 0.25} : {exposure: 0.25, __test: marker},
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
const bytesFor = leaseId => {
  const bytes = new Uint8Array(SIZE);
  for (let i = 0; i < bytes.length; ++i) bytes[i] = (leaseId.length + i * 13) & 0xff;
  return bytes;
};

function setup(t, options = {}) {
  const engine = new RenderV2Engine({binary: process.execPath, args: [FAKE_ENGINE]});
  const published = [];
  const errors = [];
  const rawEvents = [];
  engine.on('render-event', value => rawEvents.push(value));
  const host = new RenderV2ShellHost({
    engine,
    readLease: async leaseId => {
      if (options.badLength === leaseId) return new Uint8Array(SIZE - 1);
      if (leaseId.startsWith('lease-')) return bytesFor(leaseId);
      throw new RenderV2LeaseReadError('lease_not_found', `missing ${leaseId}`);
    },
    onPublished: event => { published.push(event); },
    onError: error => { errors.push(error); },
  });
  t.after(async () => {
    try { await engine.terminate(); } catch {}
  });
  return {engine, host, published, errors, rawEvents};
}

test('constructor rejects malformed options before spawning', () => {
  assert.throws(() => new RenderV2ShellHost(null), TypeError);
  assert.throws(() => new RenderV2ShellHost({}), TypeError);
  assert.throws(() => new RenderV2ShellHost({engine: {}, readLease: () => {}}), TypeError);
});

test('published terminal registers leases; protocol bytes and consumer ack unregister', async t => {
  const {engine, host, published, errors} = setup(t);
  assert.equal(host.closed, false);
  assert.equal(host.registeredCount(), 0);
  const result = await host.submitIntent(intent('fit', 1));
  assert.deepEqual(result, {sessionId: SESSION, generation: 1, artProfile: ''});
  await until(() => published.length === 1, 'publish');
  const event = published[0];
  const lease = event.leases[0];
  assert.equal(host.hasLease(lease.leaseId), true);
  assert.equal(host.registeredCount(), 1);

  const url = leaseProtocolUrlV2(lease.leaseId);
  const response = await host.handle({url, method: 'GET'});
  assert.equal(response.status, 200);
  assert.equal(response.headers.get('cache-control'), 'no-store');
  assert.equal(response.headers.get('access-control-allow-origin'), '*');
  assert.equal(response.headers.get('content-length'), String(SIZE));
  assert.deepEqual(new Uint8Array(await response.arrayBuffer()), bytesFor(lease.leaseId));

  let sawBytes = 0;
  const consumed = await host.useLease(lease, (bytes, meta) => {
    assert.deepEqual(bytes, bytesFor(lease.leaseId));
    assert.equal(meta.leaseId, lease.leaseId);
    sawBytes = bytes.byteLength;
    return 'drawn';
  });
  assert.equal(consumed, 'drawn');
  assert.equal(sawBytes, SIZE);
  assert.equal(host.hasLease(lease.leaseId), false);
  assert.equal(host.registeredCount(), 0);
  assert.deepEqual(await engine.ackLease(lease), {leaseId: lease.leaseId, acknowledged: false});
  assert.deepEqual(errors, []);
  assert.equal((await host.handle(url)).status, 404);
  await host.close();
  assert.equal(host.closed, true);
  await assert.rejects(host.submitIntent(intent('fit', 2)), /closed/);
  assert.equal((await host.handle(url)).status, 503);
});

test('protocol rejects unknown lease, invalid URL and non-GET', async t => {
  const {engine, host, published} = setup(t);
  await host.submitIntent(intent('fit', 1));
  await until(() => published.length === 1, 'publish');
  const lease = published[0].leases[0];
  const missing = await host.handle(leaseProtocolUrlV2('lease-unknown'));
  assert.equal(missing.status, 404);
  assert.equal(missing.headers.get('x-captraw-lease-error'), 'lease_not_found');
  assert.deepEqual(await missing.json(), {error: {code: 'lease_not_found', message: 'lease lease-unknown: 未注册或已释放'}});
  const invalid = await host.handle({url: 'https://example.invalid/a', method: 'GET'});
  assert.equal(invalid.status, 400);
  assert.equal(invalid.headers.get('x-captraw-lease-error'), null);
  const post = await host.handle({url: leaseProtocolUrlV2(lease.leaseId), method: 'POST'});
  assert.equal(post.status, 405);
  assert.equal(host.hasLease(lease.leaseId), true);
  await engine.terminate();
});

test('duplicate terminal is discard and does not auto-ack an already published lease', async t => {
  const {engine, host, published, rawEvents} = setup(t);
  await host.submitIntent(intent('fit', 2, 'duplicate-event'));
  await until(() => rawEvents.length === 2, 'duplicate terminal pair');
  await until(() => published.length === 1, 'single published terminal');
  assert.equal(rawEvents[0].disposition.action, 'publish');
  assert.equal(rawEvents[1].disposition.action, 'discard');
  assert.equal(rawEvents[1].disposition.reason, 'duplicate');
  const lease = published[0].leases[0];
  await until(() => host.hasLease(lease.leaseId), 'registered lease');
  await new Promise(resolvePromise => setTimeout(resolvePromise, 30));
  assert.equal(host.hasLease(lease.leaseId), true);
  const ok = await host.useLease(lease, () => 7);
  assert.equal(ok, 7);
  assert.deepEqual(await engine.ackLease(lease), {leaseId: lease.leaseId, acknowledged: false});
});

test('lease byte length mismatch maps to 502 and still releases consumer hold', async t => {
  const {engine, host, published} = setup(t, {badLength: 'lease-fit-1'});
  await host.submitIntent(intent('fit', 1));
  await until(() => published.length === 1, 'publish');
  const lease = published[0].leases[0];
  const response = await host.handle(leaseProtocolUrlV2(lease.leaseId));
  assert.equal(response.status, 502);
  assert.equal(response.headers.get('x-captraw-lease-error'), 'lease_io_error');
  await assert.rejects(host.useLease(lease, () => assert.fail('consume must not run')),
    error => error?.code === 'lease_io_error');
  await until(() => !host.hasLease(lease.leaseId), 'unregistered after failed consume');
  assert.deepEqual(await engine.ackLease(lease), {leaseId: lease.leaseId, acknowledged: false});
});

test('two consumers share one final ack and unregister after last release', async t => {
  const {engine, host, published} = setup(t);
  await host.submitIntent(intent('detail', 1));
  await until(() => published.length === 1, 'publish');
  const lease = published[0].leases[0];
  let releaseFirst;
  let markStarted;
  const started = new Promise(resolvePromise => { markStarted = resolvePromise; });
  const first = host.useLease(lease, async bytes => {
    markStarted(bytes.byteLength);
    await new Promise(resolvePromise => { releaseFirst = resolvePromise; });
    return 'first';
  });
  assert.equal(await started, SIZE);
  const second = host.useLease(lease, () => 'second');
  assert.equal(await second, 'second');
  // The first consumer still holds its retain, so the lease remains live.
  assert.equal(host.hasLease(lease.leaseId), true);
  releaseFirst();
  assert.equal(await first, 'first');
  await until(() => !host.hasLease(lease.leaseId), 'unregistered after final release');
  assert.deepEqual(await engine.ackLease(lease), {leaseId: lease.leaseId, acknowledged: false});
});
