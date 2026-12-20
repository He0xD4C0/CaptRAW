// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only JSONL peer tests: id correlation, envelope validation and
// integration with RenderV2Client (Node 26 strip-types, no dependencies).
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  RenderV2JsonlRpc,
  RenderV2RpcError,
  RenderV2Client,
  ProtocolValidationError,
} from '../../packages/contracts/render-v2.ts';

const SESSION = 'session-jsonl-1';

const intent = (kind = 'fit', generation = 1) => ({
  sessionId: SESSION,
  generation,
  adjustments: {note: 'line1\nline2\r"quoted"', futureUnknown: {nested: [1, 2]}},
  view: kind === 'fit'
    ? {kind: 'fit'}
    : {kind: 'detail', x: 4, y: 8, width: 32, height: 16},
  displayColorSpace: 'srgb',
});

const resultFor = (request) => ({
  sessionId: request.sessionId,
  generation: request.generation,
  artProfile: '',
});

const lease = (overrides = {}) => ({
  leaseId: 'lease-j-1',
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

const terminal = (overrides = {}) => ({
  event: 'render.terminal',
  sessionId: SESSION,
  generation: 1,
  jobId: 'job-fit-1',
  kind: 'fit',
  fullWidth: 32,
  fullHeight: 16,
  leases: [lease()],
  ...overrides,
});

function makePeer(options) {
  const sent = [];
  const rpc = new RenderV2JsonlRpc((line) => {
    sent.push(line);
  }, options);
  return {rpc, sent};
}

function requestOf(line) {
  assert.equal(line.endsWith('\n'), true);
  assert.equal(line.indexOf('\r'), -1);
  assert.equal(line.indexOf('\n'), line.length - 1);
  return JSON.parse(line.slice(0, -1));
}

test('request framing, generated ids and JSON escaping', async () => {
  assert.throws(() => new RenderV2JsonlRpc(null), TypeError);
  assert.throws(() => new RenderV2JsonlRpc(() => {}, {idPrefix: ''}), ProtocolValidationError);
  assert.throws(() => new RenderV2JsonlRpc(() => {}, {idPrefix: '   '}), ProtocolValidationError);
  assert.throws(() => new RenderV2JsonlRpc(() => {}, {idPrefix: 7}), ProtocolValidationError);

  const {rpc, sent} = makePeer({idPrefix: 'app-v2-'});
  const first = intent();
  const pendingFirst = rpc.call('render.intent', first);
  assert.equal(rpc.pendingCount(), 1);
  assert.equal(sent.length, 1);
  const request = requestOf(sent[0]);
  assert.deepEqual(Object.keys(request), ['id', 'method', 'params']);
  assert.equal(request.id, 'app-v2-1');
  assert.equal(request.method, 'render.intent');
  assert.deepEqual(request.params, first);
  assert.equal(request.params.adjustments.note, 'line1\nline2\r"quoted"');

  const pendingSecond = rpc.call('frame.ack', {
    leaseId: 'lease-j-1', sessionId: SESSION, generation: 1,
  });
  assert.equal(rpc.pendingCount(), 2);
  const second = requestOf(sent[1]);
  assert.equal(second.id, 'app-v2-2');
  assert.equal(second.method, 'frame.ack');
  assert.deepEqual(second.params, {leaseId: 'lease-j-1', sessionId: SESSION, generation: 1});

  rpc.handleLine(JSON.stringify({id: 'app-v2-1', result: {ok: 1}}));
  rpc.handleLine(JSON.stringify({id: 'app-v2-2', result: {leaseId: 'lease-j-1', acknowledged: true}}));
  assert.deepEqual(await pendingFirst, {ok: 1});
  assert.deepEqual(await pendingSecond, {leaseId: 'lease-j-1', acknowledged: true});
  assert.equal(rpc.pendingCount(), 0);
});

test('out-of-order responses settle matching typed ids only', async () => {
  const {rpc, sent} = makePeer();
  const first = rpc.call('render.intent', intent('fit', 1));
  const second = rpc.call('render.intent', intent('detail', 1));
  const firstRequest = requestOf(sent[0]);
  const secondRequest = requestOf(sent[1]);
  assert.equal(firstRequest.id, 'shell-v2-1');
  assert.equal(secondRequest.id, 'shell-v2-2');

  // A numeric id must not match the string id "shell-v2-2".
  assert.deepEqual(rpc.handleLine(JSON.stringify({id: 2, result: {wrong: true}})),
    {kind: 'response', id: 2, matched: false});
  assert.equal(rpc.pendingCount(), 2);
  assert.deepEqual(rpc.handleLine(JSON.stringify({id: 'unknown', result: null})),
    {kind: 'response', id: 'unknown', matched: false});
  assert.equal(rpc.pendingCount(), 2);

  assert.deepEqual(
    rpc.handleLine(JSON.stringify({id: secondRequest.id, result: resultFor(secondRequest.params)})),
    {kind: 'response', id: secondRequest.id, matched: true});
  assert.equal(rpc.pendingCount(), 1);
  assert.deepEqual(await second, resultFor(secondRequest.params));
  assert.deepEqual(
    rpc.handleLine(JSON.stringify({id: firstRequest.id, result: resultFor(firstRequest.params)})),
    {kind: 'response', id: firstRequest.id, matched: true});
  assert.deepEqual(await first, resultFor(firstRequest.params));
  assert.equal(rpc.pendingCount(), 0);
});

test('error envelopes reject with RenderV2RpcError and unknown ids are inert', async () => {
  const {rpc, sent} = makePeer();
  const pending = rpc.call('render.intent', intent());
  const request = requestOf(sent[0]);
  assert.deepEqual(
    rpc.handleLine(JSON.stringify({
      id: request.id,
      error: {code: 'stale_generation', message: 'generation is stale'},
    })),
    {kind: 'response', id: request.id, matched: true});
  await assert.rejects(pending, (error) => {
    assert.equal(error instanceof RenderV2RpcError, true);
    assert.equal(error.name, 'RenderV2RpcError');
    assert.equal(error.code, 'stale_generation');
    assert.equal(error.message, 'stale_generation: generation is stale');
    return true;
  });
  assert.equal(rpc.pendingCount(), 0);
  assert.deepEqual(rpc.handleLine(JSON.stringify({
    id: 'unknown-id', error: {code: 'internal_error', message: 'ignored'},
  })), {kind: 'response', id: 'unknown-id', matched: false});
});

test('malformed responses reject a matching pending call before throwing', async () => {
  for (const malformed of [
    {result: {}, error: {code: 'x', message: 'y'}},
    {},
    {extra: true},
  ]) {
    const {rpc, sent} = makePeer();
    const pending = rpc.call('render.intent', intent());
    const request = requestOf(sent[0]);
    assert.throws(
      () => rpc.handleLine(JSON.stringify({id: request.id, ...malformed})),
      ProtocolValidationError);
    await assert.rejects(pending, ProtocolValidationError);
    assert.equal(rpc.pendingCount(), 0);
  }
  for (const badError of [
    null,
    'bad',
    {code: '', message: 'm'},
    {code: 'c', message: ''},
    {code: 'c', message: 'm', extra: 1},
    {code: 'c'},
  ]) {
    const {rpc, sent} = makePeer();
    const pending = rpc.call('render.intent', intent());
    const request = requestOf(sent[0]);
    assert.throws(
      () => rpc.handleLine(JSON.stringify({id: request.id, error: badError})),
      ProtocolValidationError);
    await assert.rejects(pending, ProtocolValidationError);
    assert.equal(rpc.pendingCount(), 0);
  }
});

test('malformed response without a usable id throws without settling unrelated pending', async () => {
  const {rpc, sent} = makePeer();
  const pending = rpc.call('render.intent', intent());
  for (const line of [
    '{"result":{}}',
    '{"id":"","result":{}}',
    '{"id":"   ","result":{}}',
    '{"id":null,"result":{}}',
    '{"id":true,"result":{}}',
    '{"id":[],"result":{}}',
  ]) {
    assert.throws(() => rpc.handleLine(line), ProtocolValidationError);
  }
  assert.equal(rpc.pendingCount(), 1);
  rpc.handleLine(JSON.stringify({id: requestOf(sent[0]).id, result: {fine: true}}));
  assert.deepEqual(await pending, {fine: true});
  assert.equal(rpc.pendingCount(), 0);
});

test('event lines are validated and returned without touching pending calls', async () => {
  const {rpc, sent} = makePeer();
  const pending = rpc.call('render.intent', intent());
  const event = terminal();
  const incoming = rpc.handleLine(JSON.stringify(event));
  assert.equal(incoming.kind, 'event');
  assert.deepEqual(incoming.event, event);
  assert.equal(rpc.pendingCount(), 1);
  assert.throws(() => rpc.handleLine(JSON.stringify({...event, id: 'event-with-id'})),
    ProtocolValidationError);
  assert.throws(() => rpc.handleLine(JSON.stringify({event: 'render.unknown'})),
    ProtocolValidationError);
  assert.throws(() => rpc.handleLine(JSON.stringify(terminal({leases: []}))),
    ProtocolValidationError);
  assert.equal(rpc.pendingCount(), 1);
  const request = requestOf(sent[0]);
  rpc.handleLine(JSON.stringify({id: request.id, result: resultFor(request.params)}));
  await pending;
});

test('line framing rejects empty, terminated, non-object and malformed JSON lines', () => {
  const {rpc} = makePeer();
  for (const line of [
    '',
    '   ',
    'not json',
    '{"id":"x","result":{}}\n',
    '{"id":"x","result":{}}\r',
    '{"id":"x","result":{}}\r\n',
    '[]',
    'null',
    '"text"',
    '42',
    '{"event":"render.terminal","event":"render.terminal"}',
  ]) {
    assert.throws(() => rpc.handleLine(line), ProtocolValidationError, JSON.stringify(line));
  }
});

test('writeLine failures and abortPending reject exactly the pending calls', async () => {
  {
    const rpc = new RenderV2JsonlRpc(() => {
      throw new Error('broken pipe');
    });
    await assert.rejects(rpc.call('render.intent', intent()), /broken pipe/);
    assert.equal(rpc.pendingCount(), 0);
  }
  {
    const rpc = new RenderV2JsonlRpc(async () => {
      throw new Error('async write failed');
    });
    await assert.rejects(rpc.call('render.intent', intent()), /async write failed/);
    assert.equal(rpc.pendingCount(), 0);
  }
  {
    const sent = [];
    const rpc = new RenderV2JsonlRpc(async (line) => { sent.push(line); });
    const pending = rpc.call('render.intent', intent());
    await Promise.resolve();
    assert.equal(rpc.pendingCount(), 1, 'a successful async write waits for a response');
    rpc.handleLine(JSON.stringify({id: requestOf(sent[0]).id, result: {root: true}}));
    assert.deepEqual(await pending, {root: true});
  }
  {
    const {rpc, sent} = makePeer();
    const a = rpc.call('render.intent', intent('fit', 1));
    const b = rpc.call('frame.ack', {leaseId: 'lease-j-1', sessionId: SESSION, generation: 1});
    rpc.abortPending(new Error('engine exited'));
    await assert.rejects(a, /engine exited/);
    await assert.rejects(b, /engine exited/);
    assert.equal(rpc.pendingCount(), 0);
    rpc.abortPending();
    const c = rpc.call('render.intent', intent('fit', 2));
    const request = requestOf(sent[2]);
    assert.equal(request.id, 'shell-v2-3', 'ids stay monotonic across abort');
    rpc.handleLine(JSON.stringify({id: request.id, result: resultFor(request.params)}));
    assert.equal((await c).generation, 2);
  }
});

test('RenderV2Client + RenderV2JsonlRpc end-to-end with delayed out-of-order replies', async () => {
  const sent = [];
  const rpc = new RenderV2JsonlRpc((line) => { sent.push(line); });
  const client = new RenderV2Client((method, params) => rpc.call(method, params));

  const fit = intent('fit', 7);
  const fitPending = client.submitIntent(fit);
  const fitRequest = requestOf(sent[0]);
  assert.equal(fitRequest.id, 'shell-v2-1');
  assert.equal(fitRequest.method, 'render.intent');
  const detailRequestIntent = intent('detail', 7);
  const detailPending = client.submitIntent(detailRequestIntent);
  const detailRequest = requestOf(sent[1]);
  assert.equal(detailRequest.id, 'shell-v2-2');
  assert.equal(client.watermark(SESSION, 'fit'), null);
  assert.equal(client.watermark(SESSION, 'detail'), null);

  // Respond detail first; both arrive as JSONL text and settle their own calls.
  assert.equal(rpc.handleLine(JSON.stringify({
    id: detailRequest.id, result: resultFor(detailRequest.params),
  })).kind, 'response');
  await detailPending;
  assert.equal(client.watermark(SESSION, 'detail'), 7);
  assert.equal(client.watermark(SESSION, 'fit'), null);
  rpc.handleLine(JSON.stringify({id: fitRequest.id, result: resultFor(fitRequest.params)}));
  await fitPending;
  assert.equal(client.watermark(SESSION, 'fit'), 7);
  assert.equal(rpc.pendingCount(), 0);

  const detailTerminal = terminal({
    kind: 'detail',
    generation: 7,
    jobId: 'job-detail-7',
    leases: [lease({kind: 'detail', generation: 7})],
  });
  const eventLine = rpc.handleLine(JSON.stringify(detailTerminal));
  assert.equal(eventLine.kind, 'event');
  const disposition = client.handleEvent(eventLine.event);
  assert.equal(disposition.action, 'publish');
  assert.equal(disposition.event.leases.length, 1);

  const ackPromise = client.ackLease(eventLine.event.leases[0]);
  const ackRequest = requestOf(sent[2]);
  assert.equal(ackRequest.method, 'frame.ack');
  assert.deepEqual(ackRequest.params, {
    leaseId: 'lease-j-1', sessionId: SESSION, generation: 7,
  });
  rpc.handleLine(JSON.stringify({
    id: ackRequest.id, result: {leaseId: 'lease-j-1', acknowledged: true},
  }));
  assert.deepEqual(await ackPromise, {leaseId: 'lease-j-1', acknowledged: true});
  assert.equal(rpc.pendingCount(), 0);
});

test('Core RPC error and write failure reach client callers without advancing watermarks', async () => {
  {
    const sent = [];
    const rpc = new RenderV2JsonlRpc((line) => { sent.push(line); });
    const client = new RenderV2Client((method, params) => rpc.call(method, params));
    const pending = client.submitIntent(intent('fit', 3));
    const request = requestOf(sent[0]);
    rpc.handleLine(JSON.stringify({
      id: request.id,
      error: {code: 'stale_generation', message: 'accepted watermark is higher'},
    }));
    await assert.rejects(pending, (error) => {
      assert.equal(error instanceof RenderV2RpcError, true);
      assert.equal(error.code, 'stale_generation');
      return true;
    });
    assert.equal(client.watermark(SESSION, 'fit'), null);
    assert.equal(rpc.pendingCount(), 0);
  }
  {
    const rpc = new RenderV2JsonlRpc(() => {
      throw new Error('stdio closed');
    });
    const client = new RenderV2Client((method, params) => rpc.call(method, params));
    await assert.rejects(client.submitIntent(intent('fit', 4)), /stdio closed/);
    assert.equal(client.watermark(SESSION, 'fit'), null);
    assert.equal(rpc.pendingCount(), 0);
  }
});
