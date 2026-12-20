// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only Shell-side v2 control client contract tests (Node 26 TS strip).
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  RenderV2Client,
  ProtocolValidationError,
  streamKeyV2,
} from '../../packages/contracts/render-v2.ts';

const SESSION = 'session-shell-1';

const intent = (kind = 'fit', generation = 1, sessionId = SESSION, overrides = {}) => ({
  sessionId,
  generation,
  adjustments: {
    exposure: 0.35,
    futureUnknownGroup: {model: 'vendor-v9', parameters: [1, 2, {nested: true}]},
  },
  view: kind === 'fit'
    ? {kind: 'fit'}
    : {kind: 'detail', x: 120, y: 80, width: 64, height: 48},
  displayColorSpace: 'display-p3',
  ...overrides,
});

const intentResult = (request) => ({
  sessionId: request.sessionId,
  generation: request.generation,
  artProfile: 'Adobe Standard',
});

const makeLease = (sessionId, kind, generation, role = 'base', overrides = {}) => ({
  leaseId: `lease-${role}-${kind}-${generation}`,
  sessionId,
  generation,
  kind,
  role,
  x: 0,
  y: 0,
  width: 16,
  height: 8,
  rowBytes: role === 'linear' ? 16 * 8 : 16 * 4,
  encoding: role === 'linear' ? 'rgba16float-le' : 'rgba8',
  colorSpace: role === 'linear' ? 'display-p3' : 'srgb',
  ...overrides,
});

const terminalEvent = (kind = 'fit', generation = 1, overrides = {}) => ({
  event: 'render.terminal',
  sessionId: SESSION,
  generation,
  jobId: `job-${kind}-${generation}`,
  kind,
  fullWidth: 4000,
  fullHeight: 3000,
  leases: [makeLease(SESSION, kind, generation)],
  ...overrides,
});

const errorEvent = (kind, generation = 1, overrides = {}) => ({
  event: 'render.error',
  sessionId: SESSION,
  generation,
  jobId: `job-${generation}`,
  ...(kind === undefined ? {} : {kind}),
  code: 'render_failed',
  message: 'core failed',
  ...overrides,
});

const supersededEvent = (kind = 'fit', generation = 1, supersededBy = generation + 1) => ({
  event: 'render.superseded',
  sessionId: SESSION,
  generation,
  jobId: `job-${kind}-${generation}`,
  kind,
  supersededBy,
});

function makeClient(overrides = {}) {
  const calls = [];
  const transport = async (method, params) => {
    calls.push({method, params});
    if (method === 'render.intent') {
      if (overrides.intent) return overrides.intent(params);
      return intentResult(params);
    }
    if (overrides.ack) return overrides.ack(params);
    return {leaseId: params.leaseId, acknowledged: true};
  };
  return {client: new RenderV2Client(transport), calls};
}

test('constructor, initial generation and watermark snapshot', () => {
  assert.throws(() => new RenderV2Client(null), TypeError);
  assert.throws(() => new RenderV2Client(undefined), TypeError);
  const {client} = makeClient();
  assert.equal(client.watermark(SESSION, 'fit'), null);
  assert.equal(client.watermark(SESSION, 'detail'), null);
  assert.equal(client.nextGeneration(SESSION, 'fit'), 1);
  assert.equal(client.nextGeneration(SESSION, 'detail'), 1);
  assert.equal(client.watermarks().size, 0);
  assert.throws(() => client.nextGeneration(' ', 'fit'), ProtocolValidationError);
  assert.throws(() => client.watermark(SESSION, 'before'), ProtocolValidationError);
});

test('submitIntent validates, preserves opaque params and advances only accepted streams', async () => {
  const {client, calls} = makeClient();
  const fit7 = intent('fit', 7);
  const result = await client.submitIntent(fit7);
  assert.deepEqual(result, intentResult(fit7));
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, 'render.intent');
  assert.equal(calls[0].params, fit7);
  assert.equal(calls[0].params.adjustments.futureUnknownGroup.model, 'vendor-v9');
  assert.equal(client.watermark(SESSION, 'fit'), 7);
  assert.equal(client.watermark(SESSION, 'detail'), null);
  assert.deepEqual(client.nextGeneration(SESSION, 'fit'), 8);
  assert.deepEqual(client.nextGeneration(SESSION, 'detail'), 1);
  const snapshot = client.watermarks();
  assert.equal(snapshot instanceof Map, true);
  assert.equal(snapshot.get(streamKeyV2(SESSION, 'fit')), 7);
  snapshot.set(streamKeyV2(SESSION, 'fit'), 99);
  assert.equal(client.watermark(SESSION, 'fit'), 7, 'watermark() copy must not mutate client');

  const fit7Again = intent('fit', 7);
  await assert.rejects(client.submitIntent(fit7Again), ProtocolValidationError);
  assert.equal(calls.length, 1, 'stale local intent must not reach transport');
  await assert.rejects(client.submitIntent(intent('fit', 6)), ProtocolValidationError);
  assert.equal(calls.length, 1);
  await assert.rejects(client.submitIntent(intent('fit', 0)), ProtocolValidationError);
  await assert.rejects(client.submitIntent({...fit7, view: {kind: 'fit', x: 1}}), ProtocolValidationError);
  assert.equal(calls.length, 1, 'invalid intents must not reach transport');

  // detail is an independent stream: same generation is accepted, fit stays 7.
  const detail7 = intent('detail', 7);
  await client.submitIntent(detail7);
  assert.equal(client.watermark(SESSION, 'fit'), 7);
  assert.equal(client.watermark(SESSION, 'detail'), 7);
  assert.equal(calls.length, 2);
  assert.equal(calls[1].params, detail7);
  await client.submitIntent(intent('fit', 8));
  assert.equal(client.watermark(SESSION, 'fit'), 8);
  assert.equal(client.watermark(SESSION, 'detail'), 7);
  await assert.rejects(client.submitIntent(intent('detail', 7)), ProtocolValidationError);
  await client.submitIntent(intent('detail', 8));
  assert.equal(client.watermark(SESSION, 'detail'), 8);

  // Cross-session isolation.
  await client.submitIntent(intent('fit', 1, 'session-shell-2'));
  assert.equal(client.watermark(SESSION, 'fit'), 8);
  assert.equal(client.watermark('session-shell-2', 'fit'), 1);
});

test('failed or mismatched response never advances the watermark', async () => {
  let mode = 'bad-session';
  const calls = [];
  const client = new RenderV2Client(async (method, params) => {
    calls.push({method, params});
    assert.equal(method, 'render.intent');
    if (mode === 'bad-session') {
      return {sessionId: 'other-session', generation: params.generation, artProfile: 'x'};
    }
    if (mode === 'bad-generation') {
      return {sessionId: params.sessionId, generation: params.generation + 1, artProfile: 'x'};
    }
    if (mode === 'bad-shape') {
      return {sessionId: params.sessionId, generation: params.generation};
    }
    if (mode === 'transport-error') throw new Error('stale_generation from Core');
    return {sessionId: params.sessionId, generation: params.generation, artProfile: ''};
  });
  const request = intent('fit', 5);
  await assert.rejects(client.submitIntent(request), ProtocolValidationError);
  assert.equal(client.watermark(SESSION, 'fit'), null);
  mode = 'bad-generation';
  await assert.rejects(client.submitIntent(request), ProtocolValidationError);
  assert.equal(client.watermark(SESSION, 'fit'), null);
  mode = 'bad-shape';
  await assert.rejects(client.submitIntent(request), ProtocolValidationError);
  assert.equal(client.watermark(SESSION, 'fit'), null);
  mode = 'transport-error';
  await assert.rejects(client.submitIntent(request), /stale_generation from Core/);
  assert.equal(client.watermark(SESSION, 'fit'), null);
  mode = 'ok';
  const accepted = await client.submitIntent(request);
  assert.equal(accepted.artProfile, '');
  assert.equal(client.watermark(SESSION, 'fit'), 5);
  assert.equal(calls.length, 5);
});

test('overlapping intent responses cannot regress the per-stream watermark', async () => {
  const pending = [];
  const client = new RenderV2Client((method, params) => {
    assert.equal(method, 'render.intent');
    return new Promise((resolve) => pending.push({params, resolve}));
  });
  const first = client.submitIntent(intent('fit', 10));
  const second = client.submitIntent(intent('fit', 11));
  assert.equal(pending.length, 2);
  pending[1].resolve(intentResult(pending[1].params));
  assert.equal((await second).generation, 11);
  assert.equal(client.watermark(SESSION, 'fit'), 11);
  pending[0].resolve(intentResult(pending[0].params));
  assert.equal((await first).generation, 10);
  assert.equal(client.watermark(SESSION, 'fit'), 11, 'late lower generation must not regress');
  assert.equal(client.nextGeneration(SESSION, 'fit'), 12);
});

test('nextGeneration rejects exhaustion of safe-integer generations', async () => {
  const {client} = makeClient();
  const max = Number.MAX_SAFE_INTEGER;
  await client.submitIntent(intent('fit', max));
  assert.equal(client.watermark(SESSION, 'fit'), max);
  assert.throws(() => client.nextGeneration(SESSION, 'fit'), ProtocolValidationError);
  assert.equal(client.nextGeneration(SESSION, 'detail'), 1);
});

test('terminal events: publish, independent streams, dedupe and stale discard', async () => {
  const {client, calls} = makeClient();
  const unknownTerminal = terminalEvent('fit', 1);
  assert.deepEqual(client.handleEvent(unknownTerminal),
    {action: 'discard', event: unknownTerminal, reason: 'unknown_stream'});
  assert.equal(calls.length, 0);

  await client.submitIntent(intent('fit', 7));
  await client.submitIntent(intent('detail', 7));
  const fitAhead = terminalEvent('fit', 8);
  assert.deepEqual(client.handleEvent(fitAhead),
    {action: 'discard', event: fitAhead, reason: 'not_current_generation'});

  const fit7 = terminalEvent('fit', 7);
  assert.deepEqual(client.handleEvent(fit7), {action: 'publish', event: fit7});
  assert.deepEqual(client.handleEvent(fit7),
    {action: 'discard', event: fit7, reason: 'duplicate'});
  const detail7 = terminalEvent('detail', 7);
  assert.deepEqual(client.handleEvent(detail7), {action: 'publish', event: detail7});
  assert.deepEqual(client.handleEvent(detail7),
    {action: 'discard', event: detail7, reason: 'duplicate'});

  // A newer accepted detail generation makes old detail frames non-current;
  // fit remains publishable at its own generation.
  await client.submitIntent(intent('detail', 8));
  const detailLate = terminalEvent('detail', 7);
  assert.deepEqual(client.handleEvent(detailLate),
    {action: 'discard', event: detailLate, reason: 'not_current_generation'});
  const fitStill7 = terminalEvent('fit', 7, {jobId: 'duplicate-after-still-current'});
  assert.deepEqual(client.handleEvent(fitStill7),
    {action: 'discard', event: fitStill7, reason: 'duplicate'});

  // Cross-session event is ignored/discarded without touching SESSION state.
  const cross = terminalEvent('fit', 1, {
    sessionId: 'other-session',
    leases: [makeLease('other-session', 'fit', 1)],
  });
  assert.deepEqual(client.handleEvent(cross),
    {action: 'discard', event: cross, reason: 'unknown_stream'});

  // Terminal with multiple leases is returned whole for the Shell consumers.
  await client.submitIntent(intent('detail', 9));
  const multi = terminalEvent('detail', 9, {
    leases: [
      makeLease(SESSION, 'detail', 9),
      makeLease(SESSION, 'detail', 9, 'mask', {maskId: 'mask-4'}),
      makeLease(SESSION, 'detail', 9, 'linear', {outputProfile: 'display-p3'}),
    ],
  });
  const disposition = client.handleEvent(multi);
  assert.equal(disposition.action, 'publish');
  assert.equal(disposition.event.leases.length, 3);
  assert.equal(disposition.event.leases[1].role, 'mask');
});

test('error and superseded events only settle the current generation once', async () => {
  const {client} = makeClient();
  await client.submitIntent(intent('fit', 7));
  await client.submitIntent(intent('detail', 7));

  const staleError = errorEvent('fit', 6);
  assert.deepEqual(client.handleEvent(staleError),
    {action: 'ignore', event: staleError, reason: 'not_current_generation'});
  const unknownError = errorEvent('fit', 1, {sessionId: 'unknown-session'});
  assert.deepEqual(client.handleEvent(unknownError),
    {action: 'ignore', event: unknownError, reason: 'unknown_stream'});
  const noKind = errorEvent(undefined, 7);
  assert.deepEqual(client.handleEvent(noKind),
    {action: 'ignore', event: noKind, reason: 'unknown_stream'});

  const fitError = errorEvent('fit', 7);
  assert.deepEqual(client.handleEvent(fitError), {action: 'error', event: fitError});
  assert.deepEqual(client.handleEvent(fitError),
    {action: 'ignore', event: fitError, reason: 'duplicate'});
  // error on fit does not affect the independent detail stream.
  const detailSuperseded = supersededEvent('detail', 7, 8);
  assert.deepEqual(client.handleEvent(detailSuperseded),
    {action: 'superseded', event: detailSuperseded});
  assert.deepEqual(client.handleEvent(detailSuperseded),
    {action: 'ignore', event: detailSuperseded, reason: 'duplicate'});
  const detailTerminal = terminalEvent('detail', 7);
  assert.deepEqual(client.handleEvent(detailTerminal),
    {action: 'discard', event: detailTerminal, reason: 'duplicate'});

  // After a newer accepted generation, old error/superseded/terminal are stale.
  await client.submitIntent(intent('fit', 8));
  const lateFitError = errorEvent('fit', 7);
  assert.deepEqual(client.handleEvent(lateFitError),
    {action: 'ignore', event: lateFitError, reason: 'not_current_generation'});
  const fit8Error = errorEvent('fit', 8);
  assert.deepEqual(client.handleEvent(fit8Error), {action: 'error', event: fit8Error});
  await client.submitIntent(intent('detail', 8));
  const lateSuperseded = supersededEvent('detail', 7, 8);
  assert.deepEqual(client.handleEvent(lateSuperseded),
    {action: 'ignore', event: lateSuperseded, reason: 'not_current_generation'});
  const detail8Terminal = terminalEvent('detail', 8);
  assert.deepEqual(client.handleEvent(detail8Terminal),
    {action: 'publish', event: detail8Terminal});
});

test('malformed events throw without changing watermark or settled state', async () => {
  const {client, calls} = makeClient();
  await client.submitIntent(intent('fit', 1));
  assert.throws(() => client.handleEvent({event: 'render.terminal'}), ProtocolValidationError);
  assert.throws(() => client.handleEvent(null), ProtocolValidationError);
  assert.throws(() => client.handleEvent({event: 'render.unknown'}), ProtocolValidationError);
  assert.equal(client.watermark(SESSION, 'fit'), 1);
  const terminal = terminalEvent('fit', 1);
  assert.deepEqual(client.handleEvent(terminal), {action: 'publish', event: terminal});
  assert.equal(calls.length, 1, 'handleEvent itself never calls transport');
});

test('reset clears watermarks, settled dedupe and lease holds', async () => {
  const {client} = makeClient();
  await client.submitIntent(intent('fit', 4));
  const first = terminalEvent('fit', 4);
  assert.equal(client.handleEvent(first).action, 'publish');
  assert.equal(client.handleEvent(first).reason, 'duplicate');
  const release = client.retainLease({leaseId: 'lease-reset', sessionId: SESSION, generation: 4});
  assert.equal(typeof release, 'function');
  client.reset();
  assert.equal(client.watermark(SESSION, 'fit'), null);
  assert.equal(client.nextGeneration(SESSION, 'fit'), 1);
  await client.submitIntent(intent('fit', 4));
  assert.deepEqual(client.handleEvent(first), {action: 'publish', event: first});
});

test('ackLease validates the exact three-field ack and result identity', async () => {
  const ackCalls = [];
  let behavior = 'ok';
  const client = new RenderV2Client(async (method, params) => {
    assert.equal(method, 'frame.ack');
    ackCalls.push(params);
    if (behavior === 'throw') throw new Error('frame ack transport failed');
    if (behavior === 'mismatch') return {leaseId: 'other-lease', acknowledged: true};
    if (behavior === 'false') return {leaseId: params.leaseId, acknowledged: false};
    return {leaseId: params.leaseId, acknowledged: true};
  });
  const lease = {leaseId: 'lease-ack-1', sessionId: SESSION, generation: 4, role: 'base', width: 16};
  assert.deepEqual(await client.ackLease(lease), {leaseId: 'lease-ack-1', acknowledged: true});
  assert.deepEqual(ackCalls[0], {leaseId: 'lease-ack-1', sessionId: SESSION, generation: 4});
  assert.deepEqual(Object.keys(ackCalls[0]), ['leaseId', 'sessionId', 'generation']);

  behavior = 'false';
  assert.deepEqual(await client.ackLease(lease), {leaseId: 'lease-ack-1', acknowledged: false});
  behavior = 'mismatch';
  await assert.rejects(client.ackLease(lease), ProtocolValidationError);
  behavior = 'throw';
  await assert.rejects(client.ackLease(lease), /frame ack transport failed/);
  assert.equal(ackCalls.length, 4);

  await assert.rejects(client.ackLease({leaseId: '', sessionId: SESSION, generation: 4}),
    ProtocolValidationError);
  await assert.rejects(client.ackLease({leaseId: 'lease', sessionId: ' ', generation: 4}),
    ProtocolValidationError);
  await assert.rejects(client.ackLease({leaseId: 'lease', sessionId: SESSION, generation: 0}),
    ProtocolValidationError);
  await assert.rejects(client.ackLease(null), ProtocolValidationError);
  assert.equal(ackCalls.length, 4, 'invalid lease identities must not reach transport');
});

test('retainLease acknowledges once after the final consumer releases', async () => {
  const ackCalls = [];
  let resolveAck;
  const client = new RenderV2Client((method, params) => {
    assert.equal(method, 'frame.ack');
    ackCalls.push(params);
    return new Promise((resolve) => { resolveAck = resolve; });
  });
  const lease = {leaseId: 'lease-multi', sessionId: SESSION, generation: 5};
  const releaseA = client.retainLease(lease);
  const releaseB = client.retainLease(lease);
  const releaseC = client.retainLease(lease);
  assert.equal(await releaseA(), null);
  assert.equal(await releaseB(), null);
  assert.equal(ackCalls.length, 0, 'not all consumers are done yet');
  const finalAck = releaseC();
  assert.equal(ackCalls.length, 1);
  assert.deepEqual(ackCalls[0], {leaseId: 'lease-multi', sessionId: SESSION, generation: 5});
  assert.throws(() => client.retainLease(lease), ProtocolValidationError,
    'cannot add a consumer after the final release started');
  resolveAck({leaseId: 'lease-multi', acknowledged: true});
  assert.deepEqual(await finalAck, {leaseId: 'lease-multi', acknowledged: true});
  await assert.rejects(releaseC(), /重复释放/);
  await assert.rejects(releaseA(), /重复释放/);
  assert.equal(ackCalls.length, 1);
});

test('lease holds are independent and transport failure leaves a retry path', async () => {
  const ackCalls = [];
  let fail = true;
  const client = new RenderV2Client(async (method, params) => {
    assert.equal(method, 'frame.ack');
    ackCalls.push(params);
    if (fail) throw new Error('ack transport down');
    return {leaseId: params.leaseId, acknowledged: true};
  });
  const leaseA = {leaseId: 'lease-a', sessionId: SESSION, generation: 2};
  const leaseB = {leaseId: 'lease-b', sessionId: SESSION, generation: 2};
  const releaseA = client.retainLease(leaseA);
  const releaseB = client.retainLease(leaseB);
  await assert.rejects(releaseA(), /ack transport down/);
  assert.equal(ackCalls.length, 1);
  assert.throws(() => client.retainLease(leaseA), ProtocolValidationError);
  fail = false;
  assert.deepEqual(await releaseB(),
    {leaseId: 'lease-b', acknowledged: true}, 'failure of lease A does not block lease B');
  assert.equal(ackCalls.length, 2);
  // Explicit retry of lease A's ack remains possible and is idempotent.
  assert.deepEqual(await client.ackLease(leaseA),
    {leaseId: 'lease-a', acknowledged: true});
  assert.equal(ackCalls.length, 3);
  client.reset();
  const retainedAfterReset = client.retainLease(leaseA);
  assert.equal(typeof retainedAfterReset, 'function');
  fail = false;
});
