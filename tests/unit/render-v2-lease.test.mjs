// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only lease byte transport/consumer tests (Node 26 strip-types).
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

const {
  RenderV2LeaseConsumer,
  RenderV2LeaseReadError,
  expectedLeaseByteLengthV2,
  readLeaseBytesV2,
} = await import('../../packages/desktop-core/src/engine/render-v2-lease.ts');
const {RenderV2Client, ProtocolValidationError} = await import(
  pathToFileURL(resolve(repoRoot, 'packages/contracts/render-v2.ts')).href);
const {RenderV2Engine} = await import(
  '../../packages/desktop-core/src/engine/render-v2-engine.ts');

const SESSION = 'session-lease-1';
const FAKE_ENGINE = resolve(repoRoot, 'tests/support/fake-render-v2-engine.mjs');

const baseLease = (overrides = {}) => ({
  leaseId: 'lease-base-1',
  sessionId: SESSION,
  generation: 1,
  kind: 'fit',
  role: 'base',
  x: 0,
  y: 0,
  width: 16,
  height: 8,
  rowBytes: 64,
  encoding: 'rgba8',
  colorSpace: 'srgb',
  ...overrides,
});

const linearLease = (overrides = {}) => baseLease({
  leaseId: 'lease-linear-1',
  role: 'linear',
  width: 257,
  height: 129,
  rowBytes: 257 * 8,
  encoding: 'rgba16float-le',
  colorSpace: 'display-p3',
  outputProfile: 'display-p3',
  ...overrides,
});

const ackClient = (onAck) => new RenderV2Client(async (method, params) => {
  assert.equal(method, 'frame.ack');
  await onAck(params);
  return {leaseId: params.leaseId, acknowledged: true};
});

function deferred() {
  let resolve;
  const promise = new Promise((done) => { resolve = done; });
  return {promise, resolve};
}

async function until(predicate, label, timeoutMs = 3000) {
  const deadline = Date.now() + timeoutMs;
  while (!predicate()) {
    if (Date.now() > deadline) throw new Error(`timeout waiting for ${label}`);
    await new Promise((done) => setTimeout(done, 5));
  }
}

test('expected lease byte length and metadata validation', async () => {
  assert.equal(expectedLeaseByteLengthV2(baseLease()), 512);
  assert.equal(expectedLeaseByteLengthV2(linearLease()), 257 * 8 * 129);
  assert.throws(() => expectedLeaseByteLengthV2(baseLease({rowBytes: 60})),
    ProtocolValidationError);
  assert.throws(() => expectedLeaseByteLengthV2(baseLease({encoding: 'png'})),
    ProtocolValidationError);
  assert.throws(() => expectedLeaseByteLengthV2(baseLease({pixels: new Uint8Array(512)})),
    ProtocolValidationError);
  let reads = 0;
  await assert.rejects(readLeaseBytesV2(baseLease({rowBytes: 64, width: 17}),
    async () => { reads++; return new ArrayBuffer(512); }), ProtocolValidationError);
  assert.equal(reads, 0, 'invalid metadata must reject before transport');
  await assert.rejects(readLeaseBytesV2(baseLease(), null), TypeError);
});

test('reads ArrayBuffer, Uint8Array view and Node Buffer of exact length', async () => {
  const expected = expectedLeaseByteLengthV2(baseLease());
  const buffer = new ArrayBuffer(expected);
  const view = new Uint8Array(buffer);
  for (let i = 0; i < expected; i++) view[i] = i & 0xff;
  const readIds = [];
  const fromArrayBuffer = await readLeaseBytesV2(baseLease(), async (leaseId) => {
    readIds.push(leaseId);
    return buffer;
  });
  assert.equal(fromArrayBuffer.byteLength, expected);
  assert.equal(fromArrayBuffer[0], 0);
  assert.equal(fromArrayBuffer[255], 255);
  assert.deepEqual(readIds, ['lease-base-1']);

  const backing = new Uint8Array(expected + 32).fill(0xee);
  const offsetView = backing.subarray(16, 16 + expected);
  offsetView[0] = 0x42;
  offsetView[expected - 1] = 0x24;
  const fromView = await readLeaseBytesV2(baseLease(), () => offsetView);
  assert.equal(fromView, offsetView);
  assert.equal(fromView.byteLength, expected);
  assert.equal(fromView[0], 0x42);
  assert.equal(fromView[expected - 1], 0x24);

  const fromBuffer = await readLeaseBytesV2(baseLease(), () => Buffer.alloc(expected, 7));
  assert.equal(fromBuffer.byteLength, expected);
  assert.equal(fromBuffer[0], 7);

  const linearBytes = await readLeaseBytesV2(linearLease(),
    () => new ArrayBuffer(expectedLeaseByteLengthV2(linearLease())));
  assert.equal(linearBytes.byteLength, 257 * 8 * 129);
});

test('wrong lengths and non-byte transport results become lease_io_error', async () => {
  for (const raw of [
    new ArrayBuffer(511),
    new ArrayBuffer(513),
    new DataView(new ArrayBuffer(512)),
    new Uint16Array(256),
    null,
    undefined,
    '512 bytes',
  ]) {
    await assert.rejects(readLeaseBytesV2(baseLease(), async () => raw), (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.name, 'RenderV2LeaseReadError');
      assert.equal(error.code, 'lease_io_error');
      return true;
    });
  }
  await assert.rejects(readLeaseBytesV2(baseLease(), async () => new ArrayBuffer(511)),
    /字节长度 511 与期望 512 不一致/);
});

test('transport failures preserve contract codes and wrap unknown failures', async () => {
  for (const code of ['lease_expired', 'lease_not_found', 'lease_io_error']) {
    const original = Object.assign(new Error('from transport'), {code});
    await assert.rejects(readLeaseBytesV2(baseLease(), async () => { throw original; }),
      (error) => {
        assert.equal(error instanceof RenderV2LeaseReadError, true);
        assert.equal(error.code, code);
        assert.equal(error.originalError, original);
        assert.equal(error.message, 'lease lease-base-1: from transport');
        return true;
      });
  }
  const alreadyMapped = new RenderV2LeaseReadError('lease_not_found', 'already mapped');
  await assert.rejects(readLeaseBytesV2(baseLease(), async () => { throw alreadyMapped; }),
    (error) => error === alreadyMapped);

  const plain = new Error('network broken');
  await assert.rejects(readLeaseBytesV2(baseLease(), async () => { throw plain; }),
    (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.code, 'lease_io_error');
      assert.equal(error.originalError, plain);
      return true;
    });
  await assert.rejects(readLeaseBytesV2(baseLease(), () => { throw 'raw failure'; }),
    (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.code, 'lease_io_error');
      assert.equal(error.originalError, 'raw failure');
      assert.equal(error.message, 'lease lease-base-1: raw failure');
      return true;
    });
});

test('useLease reads, consumes and acks only after async work completes', async () => {
  const ackCalls = [];
  const client = ackClient(async (params) => { ackCalls.push({...params}); });
  const readIds = [];
  const consumer = new RenderV2LeaseConsumer(client, async (leaseId) => {
    readIds.push(leaseId);
    return new Uint8Array(512).fill(9);
  });
  const lease = baseLease();
  const result = await consumer.useLease(lease, async (bytes, parsed) => {
    assert.equal(bytes.byteLength, 512);
    assert.equal(bytes[0], 9);
    assert.equal(parsed, lease, 'parsed lease is passed through unchanged');
    await new Promise((done) => setTimeout(done, 12));
    assert.equal(ackCalls.length, 0, 'ack must wait for consume work');
    return 'rendered';
  });
  assert.equal(result, 'rendered');
  assert.deepEqual(readIds, ['lease-base-1']);
  assert.deepEqual(ackCalls, [{
    leaseId: 'lease-base-1', sessionId: SESSION, generation: 1,
  }]);
  assert.equal(Object.keys(ackCalls[0]).length, 3);
  await assert.rejects(consumer.useLease(lease, () => 'again'), ProtocolValidationError);
  assert.equal(readIds.length, 1, 'released lease is not read again');
  assert.equal(ackCalls.length, 1);
});

test('concurrent consumers share one final ack after all complete', async () => {
  const ackCalls = [];
  const client = ackClient(async (params) => { ackCalls.push(params); });
  let reads = 0;
  const consumer = new RenderV2LeaseConsumer(client, async () => {
    reads++;
    return new Uint8Array(512);
  });
  const lease = baseLease({leaseId: 'lease-multi'});
  const startedA = deferred();
  const startedB = deferred();
  const doneA = deferred();
  const doneB = deferred();
  const pendingA = consumer.useLease(lease, async () => {
    startedA.resolve();
    await doneA.promise;
    return 'A';
  });
  const pendingB = consumer.useLease(lease, async () => {
    startedB.resolve();
    await doneB.promise;
    return 'B';
  });
  await Promise.all([startedA.promise, startedB.promise]);
  assert.equal(reads, 2);
  assert.equal(ackCalls.length, 0);
  doneA.resolve();
  assert.equal(await pendingA, 'A');
  assert.equal(ackCalls.length, 0, 'second consumer still owns the lease');
  doneB.resolve();
  assert.equal(await pendingB, 'B');
  assert.equal(ackCalls.length, 1);
  assert.deepEqual(ackCalls[0], {
    leaseId: 'lease-multi', sessionId: SESSION, generation: 1,
  });
});

test('read failure does not call consume and still releases the lease', async () => {
  const ackCalls = [];
  const client = ackClient(async (params) => { ackCalls.push(params); });
  let reads = 0;
  let consumed = false;
  const consumer = new RenderV2LeaseConsumer(client, async () => {
    reads++;
    throw Object.assign(new Error('expired'), {code: 'lease_expired'});
  });
  await assert.rejects(consumer.useLease(baseLease(), () => { consumed = true; }),
    (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.code, 'lease_expired');
      return true;
    });
  assert.equal(reads, 1);
  assert.equal(consumed, false);
  assert.equal(ackCalls.length, 1);
  await assert.rejects(consumer.useLease(baseLease(), () => {}), ProtocolValidationError);
});

test('consume and ack failures release exactly once and surface the right error', async () => {
  {
    const ackCalls = [];
    const client = ackClient(async (params) => { ackCalls.push(params); });
    const consumer = new RenderV2LeaseConsumer(client, async () => new Uint8Array(512));
    const boom = new Error('decode failed');
    await assert.rejects(consumer.useLease(baseLease(), async () => { throw boom; }),
      (error) => error === boom);
    assert.equal(ackCalls.length, 1);
  }
  {
    const ackCalls = [];
    const client = ackClient(async (params) => {
      ackCalls.push(params);
      throw new Error('ack transport down');
    });
    const consumer = new RenderV2LeaseConsumer(client, async () => new Uint8Array(512));
    const primary = new Error('primary decode error');
    await assert.rejects(consumer.useLease(baseLease(), async () => { throw primary; }),
      (error) => error === primary, 'primary error wins when release also fails');
    assert.equal(ackCalls.length, 1);
  }
  {
    const client = ackClient(async () => { throw new Error('ack transport down'); });
    const consumer = new RenderV2LeaseConsumer(client, async () => new Uint8Array(512));
    await assert.rejects(consumer.useLease(baseLease(), () => 'value'), /ack transport down/);
  }
});

test('invalid construction, lease or consumer callback never reads or acks', async () => {
  assert.throws(() => new RenderV2LeaseConsumer(null, async () => new Uint8Array(512)),
    TypeError);
  assert.throws(() => new RenderV2LeaseConsumer({}, async () => new Uint8Array(512)),
    TypeError);
  assert.throws(() => new RenderV2LeaseConsumer({
    retainLease() { return async () => null; },
  }, null), TypeError);
  const ackCalls = [];
  let reads = 0;
  const client = ackClient(async (params) => { ackCalls.push(params); });
  const consumer = new RenderV2LeaseConsumer(client, async () => {
    reads++;
    return new Uint8Array(512);
  });
  await assert.rejects(consumer.useLease(baseLease(), null), TypeError);
  await assert.rejects(consumer.useLease(baseLease({rowBytes: 63}), () => {}),
    ProtocolValidationError);
  assert.equal(reads, 0);
  assert.equal(ackCalls.length, 0);
});

test('RenderV2LeaseConsumer works end-to-end with RenderV2Engine and fake process', async () => {
  const engine = new RenderV2Engine({binary: process.execPath, args: [FAKE_ENGINE]});
  const events = [];
  engine.on('render-event', (value) => events.push(value));
  try {
    await engine.submitIntent({
      sessionId: SESSION,
      generation: 1,
      adjustments: {exposure: 0.1},
      view: {kind: 'fit'},
      displayColorSpace: 'srgb',
    });
    await until(() => events.length === 1, 'terminal event');
    assert.equal(events[0].disposition.action, 'publish');
    const lease = events[0].event.leases[0];
    const readIds = [];
    const consumer = new RenderV2LeaseConsumer(engine, async (leaseId) => {
      readIds.push(leaseId);
      return new Uint8Array(expectedLeaseByteLengthV2(lease)).fill(3);
    });
    const value = await consumer.useLease(lease, async (bytes, parsed) => {
      assert.equal(bytes.byteLength, 512);
      assert.equal(parsed.leaseId, lease.leaseId);
      return 'drawn';
    });
    assert.equal(value, 'drawn');
    assert.deepEqual(readIds, ['lease-fit-1']);
    assert.deepEqual(await engine.ackLease(lease),
      {leaseId: 'lease-fit-1', acknowledged: false});
    assert.deepEqual(await engine.close(), {code: 0, signal: null});
  } finally {
    await engine.terminate();
  }
});
