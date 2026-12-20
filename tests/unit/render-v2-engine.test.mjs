// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only RenderV2Engine process tests. No node_modules: a Node module
// resolution hook maps the workspace contract specifier to its source file.
import test from 'node:test';
import assert from 'node:assert/strict';
import {registerHooks} from 'node:module';
import {dirname, resolve} from 'node:path';
import {fileURLToPath, pathToFileURL} from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
registerHooks({
  resolve(specifier, context, nextResolve) {
    if (specifier === '@captraw/contracts/render-v2') {
      return {
        url: pathToFileURL(resolve(repoRoot, 'packages/contracts/render-v2.ts')).href,
        shortCircuit: true,
      };
    }
    return nextResolve(specifier, context);
  },
});

const {RenderV2Engine} = await import(
  '../../packages/desktop-core/src/engine/render-v2-engine.ts');
const {
  ProtocolValidationError,
  RenderV2RpcError,
} = await import('../../packages/contracts/render-v2.ts');

const FAKE_ENGINE = resolve(repoRoot, 'tests/support/fake-render-v2-engine.mjs');
const SESSION = 'session-engine-1';

const intent = (kind = 'fit', generation = 1, marker = undefined) => ({
  sessionId: SESSION,
  generation,
  adjustments: marker === undefined ? {exposure: 0.25} : {exposure: 0.25, __test: marker},
  view: kind === 'fit'
    ? {kind: 'fit'}
    : {kind: 'detail', x: 4, y: 6, width: 16, height: 8},
  displayColorSpace: 'srgb',
});

function makeEngine(env) {
  return new RenderV2Engine({
    binary: process.execPath,
    args: [FAKE_ENGINE],
    ...(env === undefined ? {} : {env}),
  });
}

async function until(predicate, label, timeoutMs = 3000) {
  const deadline = Date.now() + timeoutMs;
  while (!predicate()) {
    if (Date.now() > deadline) throw new Error(`timeout waiting for ${label}`);
    await new Promise((resolvePromise) => setTimeout(resolvePromise, 5));
  }
}

test('constructor rejects invalid options before spawning', () => {
  assert.throws(() => new RenderV2Engine(null), TypeError);
  assert.throws(() => new RenderV2Engine({binary: ''}), TypeError);
  assert.throws(() => new RenderV2Engine({binary: '   '}), TypeError);
  assert.throws(() => new RenderV2Engine({binary: 'x', args: 'not-array'}), TypeError);
  assert.throws(() => new RenderV2Engine({binary: 'x', args: ['ok', 7]}), TypeError);
  assert.throws(() => new RenderV2Engine({binary: 'x', cwd: 7}), TypeError);
  assert.throws(() => new RenderV2Engine({binary: 'x', idPrefix: ''}), ProtocolValidationError);
});

test('process wrapper accepts intents, emits terminal events and acknowledges leases', async () => {
  const engine = makeEngine();
  const events = [];
  const exits = [];
  engine.on('render-event', (value) => events.push(value));
  engine.on('engine-exit', (value) => exits.push(value));
  try {
    assert.equal(engine.alive, true);
    const fitResult = await engine.submitIntent(intent('fit', 1));
    assert.deepEqual(fitResult, {sessionId: SESSION, generation: 1, artProfile: ''});
    assert.equal(engine.watermark(SESSION, 'fit'), 1);
    await until(() => events.length === 1, 'fit terminal');
    assert.equal(events[0].event.event, 'render.terminal');
    assert.equal(events[0].event.kind, 'fit');
    assert.equal(events[0].disposition.action, 'publish');
    const fitLease = events[0].event.leases[0];
    assert.equal(fitLease.leaseId, 'lease-fit-1');

    assert.deepEqual(await engine.ackLease(fitLease),
      {leaseId: 'lease-fit-1', acknowledged: true});
    assert.deepEqual(await engine.ackLease(fitLease),
      {leaseId: 'lease-fit-1', acknowledged: false});
    assert.deepEqual(await engine.ackLease({
      leaseId: 'lease-unknown', sessionId: SESSION, generation: 1,
    }), {leaseId: 'lease-unknown', acknowledged: false});

    await engine.submitIntent(intent('detail', 1));
    assert.equal(engine.watermark(SESSION, 'detail'), 1);
    await until(() => events.length === 2, 'detail terminal');
    assert.equal(events[1].event.kind, 'detail');
    assert.equal(events[1].disposition.action, 'publish');
    assert.equal(events[1].event.leases[0].leaseId, 'lease-detail-1');
    assert.equal(engine.nextGeneration(SESSION, 'detail'), 2);
    assert.equal(engine.pendingCount(), 0);

    const tail = await engine.close();
    assert.deepEqual(tail, {code: 0, signal: null});
    assert.equal(engine.alive, false);
    assert.equal(exits.length, 1);
    assert.deepEqual(exits[0], {code: 0, signal: null});
    assert.equal(engine.stderrTail().includes('fake-v2-engine ready'), true);
  } finally {
    await engine.terminate();
  }
});

test('engine emits duplicate terminals as discard and independent retainLease releases once', async () => {
  const engine = makeEngine();
  const events = [];
  engine.on('render-event', (value) => events.push(value));
  try {
    await engine.submitIntent(intent('fit', 4, 'duplicate-event'));
    await until(() => events.length === 2, 'duplicate event pair');
    assert.equal(events[0].disposition.action, 'publish');
    assert.equal(events[1].disposition.action, 'discard');
    assert.equal(events[1].disposition.reason, 'duplicate');
    const lease = events[0].event.leases[0];
    const releaseA = engine.retainLease(lease);
    const releaseB = engine.retainLease(lease);
    assert.equal(await releaseA(), null);
    assert.deepEqual(await releaseB(), {leaseId: 'lease-fit-4', acknowledged: true});
    assert.deepEqual(await engine.ackLease(lease),
      {leaseId: 'lease-fit-4', acknowledged: false});
    assert.equal(engine.pendingCount(), 0);
  } finally {
    await engine.terminate();
  }
});

test('RPC error envelopes reject submitIntent without advancing watermarks', async () => {
  const engine = makeEngine();
  const events = [];
  engine.on('render-event', (value) => events.push(value));
  try {
    await assert.rejects(engine.submitIntent(intent('fit', 3, 'rpc-error')), (error) => {
      assert.equal(error instanceof RenderV2RpcError, true);
      assert.equal(error.code, 'stale_generation');
      assert.equal(error.message, 'stale_generation: fake stale');
      return true;
    });
    assert.equal(engine.watermark(SESSION, 'fit'), null);
    assert.equal(events.length, 0);
    assert.equal(engine.pendingCount(), 0);
    assert.equal(engine.alive, true);
  } finally {
    await engine.terminate();
  }
});

test('malformed stdout line reports protocol-error and the engine keeps serving', async () => {
  const engine = makeEngine();
  const events = [];
  const protocolErrors = [];
  engine.on('render-event', (value) => events.push(value));
  engine.on('protocol-error', (error) => protocolErrors.push(error));
  try {
    const first = await engine.submitIntent(intent('fit', 1, 'bad-event'));
    assert.equal(first.generation, 1);
    await until(() => protocolErrors.length === 1 && events.length === 1,
      'bad line then terminal');
    assert.equal(protocolErrors[0] instanceof ProtocolValidationError, true);
    assert.equal(events[0].disposition.action, 'publish');
    assert.equal(engine.watermark(SESSION, 'fit'), 1);
    assert.equal(engine.alive, true);
    await engine.submitIntent(intent('fit', 2));
    await until(() => events.length === 2, 'recovery terminal');
    assert.equal(events[1].event.generation, 2);
    assert.equal(events[1].disposition.action, 'publish');
    assert.equal(engine.watermark(SESSION, 'fit'), 2);
  } finally {
    await engine.terminate();
  }
});

test('abrupt engine exit rejects pending calls and resolves the lifecycle once', async () => {
  const engine = makeEngine();
  const exits = [];
  engine.on('engine-exit', (value) => exits.push(value));
  try {
    await assert.rejects(engine.submitIntent(intent('fit', 1, 'crash')),
      /render v2 engine exited \(5\)/);
    await until(() => exits.length === 1, 'crash exit event');
    assert.deepEqual(exits[0], {code: 5, signal: null});
    assert.equal(engine.alive, false);
    assert.equal(engine.pendingCount(), 0);
    assert.equal(engine.watermark(SESSION, 'fit'), null);
    await until(() => engine.stderrTail().includes('fake-v2-engine crashing'),
      'crash stderr tail');
    assert.deepEqual(await engine.close(), {code: 5, signal: null});
    assert.equal(exits.length, 1);
  } finally {
    await engine.terminate();
  }
});

test('closing during an asynchronous intent rejects the pending call', async () => {
  const engine = makeEngine();
  try {
    const pending = engine.submitIntent(intent('fit', 2, 'delay'));
    const exit = await engine.close();
    assert.deepEqual(exit, {code: 0, signal: null});
    await assert.rejects(pending, /render v2 engine exited \(0\)/);
    assert.equal(engine.pendingCount(), 0);
    assert.equal(engine.watermark(SESSION, 'fit'), null);
    assert.equal(engine.alive, false);
  } finally {
    await engine.terminate();
  }
});

test('stderr tail captures child diagnostics and reset clears control state', async () => {
  const engine = makeEngine();
  try {
    await until(() => engine.stderrTail().includes('fake-v2-engine ready'), 'stderr ready');
    await engine.submitIntent(intent('fit', 1));
    assert.equal(engine.watermark(SESSION, 'fit'), 1);
    engine.reset();
    assert.equal(engine.watermark(SESSION, 'fit'), null);
    assert.equal(engine.nextGeneration(SESSION, 'fit'), 1);
    await engine.submitIntent(intent('fit', 1));
    assert.equal(engine.watermark(SESSION, 'fit'), 1);
  } finally {
    await engine.terminate();
  }
});
