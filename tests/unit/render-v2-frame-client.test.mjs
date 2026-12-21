// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {RenderV2FrameClient} from '../../apps/desktop/src/lib/renderV2FrameClient.ts';

const intent = (generation = 1) => ({
  sessionId: 'session-ui-1', generation,
  adjustments: {exposure: 0.25}, view: {kind: 'fit'},
  displayColorSpace: 'srgb',
});
const lease = (overrides = {}) => ({
  leaseId: 'lease-fit-1', sessionId: 'session-ui-1', generation: 1,
  kind: 'fit', role: 'base', x: 0, y: 0, width: 4, height: 1,
  rowBytes: 16, encoding: 'rgba8', colorSpace: 'srgb', ...overrides,
});
const terminalFor = (leases, generation = 1) => ({
  event: 'render.terminal', sessionId: 'session-ui-1', generation,
  jobId: `job-${generation}`, kind: 'fit', fullWidth: 4, fullHeight: 2, leases,
});
class FakeApi {
  listeners = new Set();
  submitCalls = 0;
  ackCalls = [];
  ackFailure = null;
  onSubmit = null;
  async status() { return {available: this.available ?? true, leases: 0}; }
  onEvent(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }
  emit(event) { for (const listener of [...this.listeners]) listener(event); }
  async submitIntent(value) {
    ++this.submitCalls;
    if (this.onSubmit) await this.onSubmit(value);
    return {sessionId: value.sessionId, generation: value.generation, artProfile: ''};
  }
  async ackLease(record) {
    this.ackCalls.push(record.leaseId);
    if (this.ackFailure) throw this.ackFailure;
    return {leaseId: record.leaseId, acknowledged: true};
  }
}
const bytes16 = () => Uint8Array.from({length: 16}, (_, i) => i + 1);

test('constructor validates API/fetch/timeout', () => {
  const api = new FakeApi();
  assert.throws(() => new RenderV2FrameClient(null), TypeError);
  assert.throws(() => new RenderV2FrameClient({}), TypeError);
  assert.throws(() => new RenderV2FrameClient(api, null), TypeError);
  assert.throws(() => new RenderV2FrameClient(api, () => {}, 0), TypeError);
  assert.throws(() => new RenderV2FrameClient(api, () => {}, Infinity), TypeError);
});

test('unavailable backend rejects before submit', async () => {
  const api = new FakeApi(); api.available = false;
  const client = new RenderV2FrameClient(api, async () => { throw new Error('no fetch'); });
  await assert.rejects(client.request(intent()), /not configured/);
  assert.equal(api.submitCalls, 0);
});

test('subscribes before submit, reads encoded lease bytes, acknowledges once', async () => {
  const api = new FakeApi();
  const leaseWithSlash = lease({leaseId: 'lease/a'});
  const fetched = [];
  api.onSubmit = async value => {
    // Event can arrive before the submit RPC response resolves.
    api.emit(terminalFor([leaseWithSlash], value.generation));
  };
  const client = new RenderV2FrameClient(api, async url => {
    fetched.push(url);
    return new Response(bytes16());
  });
  const bundle = await client.request(intent());
  assert.deepEqual(fetched, ['captraw://lease/lease%2Fa']);
  assert.equal(bundle.result.generation, 1);
  assert.equal(bundle.terminal.leases[0].leaseId, 'lease/a');
  assert.deepEqual(bundle.leases[0].bytes, bytes16());
  assert.equal(api.ackCalls.length, 0);
  await client.acknowledge(bundle);
  await client.acknowledge(bundle);
  assert.deepEqual(api.ackCalls, ['lease/a']);
});

test('fetch failure acknowledges all terminal leases and keeps primary error', async () => {
  const api = new FakeApi();
  const first = lease();
  const second = lease({leaseId: 'lease-mask', role: 'mask'});
  api.onSubmit = async value => { api.emit(terminalFor([first, second], value.generation)); };
  const client = new RenderV2FrameClient(api, async url => {
    if (url.endsWith('lease-mask')) {
      return new Response(JSON.stringify({error: {code: 'lease_not_found', message: 'gone'}}),
        {status: 404, headers: {'x-captraw-lease-error': 'lease_not_found'}});
    }
    return new Response(bytes16());
  });
  await assert.rejects(client.request(intent()), /lease_not_found: gone/);
  assert.deepEqual(api.ackCalls, ['lease-fit-1', 'lease-mask']);
});

test('byte length mismatch rejects and attempts cleanup ack', async () => {
  const api = new FakeApi();
  const item = lease();
  api.onSubmit = async value => { api.emit(terminalFor([item], value.generation)); };
  api.ackFailure = new Error('ack transport down');
  const client = new RenderV2FrameClient(api, async () => new Response(new Uint8Array(15)));
  await assert.rejects(client.request(intent()), /length 15, expected 16/);
  assert.deepEqual(api.ackCalls, ['lease-fit-1']);
});

test('timeout clears pending request and allows retry', async () => {
  const api = new FakeApi();
  let emit = false;
  api.onSubmit = async value => {
    if (emit) api.emit(terminalFor([lease()], value.generation));
  };
  const client = new RenderV2FrameClient(api, async () => new Response(bytes16()), 25);
  await assert.rejects(client.request(intent()), /terminal timeout/);
  emit = true;
  const bundle = await client.request(intent());
  assert.equal(bundle.leases.length, 1);
  client.dispose();
});

test('submit rejection clears pending; acknowledge failure is retryable', async () => {
  const api = new FakeApi();
  api.onSubmit = async () => { throw new Error('stale generation'); };
  const client = new RenderV2FrameClient(api, async () => new Response(bytes16()));
  await assert.rejects(client.request(intent()), /stale generation/);
  api.onSubmit = async value => { api.emit(terminalFor([lease()], value.generation)); };
  const bundle = await client.request(intent());
  api.ackFailure = new Error('temporary');
  await assert.rejects(client.acknowledge(bundle), error =>
    error instanceof AggregateError && /acknowledgements failed/.test(error.message));
  api.ackFailure = null;
  await client.acknowledge(bundle);
  assert.equal(api.ackCalls.length, 2);
});

test('dispose unsubscribes, rejects pending requests, and blocks new work', async () => {
  const api = new FakeApi();
  const client = new RenderV2FrameClient(api, async () => new Response(bytes16()), 1000);
  const pending = client.request(intent());
  await new Promise(resolvePromise => setTimeout(resolvePromise, 5));
  assert.equal(api.listeners.size, 1);
  client.dispose();
  await assert.rejects(pending, /disposed/);
  assert.equal(api.listeners.size, 0);
  await assert.rejects(client.request(intent(2)), /disposed/);
  client.dispose();
});

test('dispose while status is pending prevents submit and registers no pending', async () => {
  const api = new FakeApi();
  let releaseStatus;
  api.status = () => new Promise(resolvePromise => { releaseStatus = resolvePromise; });
  const client = new RenderV2FrameClient(api, async () => new Response(bytes16()));
  const pending = client.request(intent());
  await new Promise(resolvePromise => setTimeout(resolvePromise, 5));
  client.dispose();
  releaseStatus({available: true, leases: 0});
  await assert.rejects(pending, /disposed/);
  assert.equal(api.submitCalls, 0);
});

test('dispose while reading lease rejects, acknowledges all leases once, and does not return bytes', async () => {
  const api = new FakeApi();
  const second = lease({leaseId: 'lease-second', role: 'mask'});
  api.onSubmit = async value => { api.emit(terminalFor([lease(), second], value.generation)); };
  let releaseFetch;
  const client = new RenderV2FrameClient(api, () => new Promise(resolvePromise => {
    releaseFetch = () => resolvePromise(new Response(bytes16()));
  }));
  const pending = client.request(intent());
  await new Promise(resolvePromise => setTimeout(resolvePromise, 5));
  client.dispose();
  releaseFetch();
  await assert.rejects(pending, /disposed/);
  assert.deepEqual(api.ackCalls, ['lease-fit-1', 'lease-second']);
});
