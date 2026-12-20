// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only captraw://lease protocol + fetch adapter tests.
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
  RenderV2LeaseProtocol,
  RenderV2LeaseConsumer,
  RenderV2LeaseReadError,
  createFetchLeaseReadV2,
  isRenderV2LeaseErrorCode,
  leaseProtocolUrlV2,
  parseLeaseProtocolUrlV2,
  readLeaseBytesV2,
} = await import('../../packages/desktop-core/src/engine/render-v2-lease.ts');
const {RenderV2Client, ProtocolValidationError} = await import(
  pathToFileURL(resolve(repoRoot, 'packages/contracts/render-v2.ts')).href);

const SESSION = 'session-protocol-1';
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

const sampleBytes = (fill = 6) => new Uint8Array(512).fill(fill);

test('lease protocol URL round-trips one encoded segment and rejects other URLs', () => {
  for (const leaseId of [
    'lease-base-1', 'a/b?c#d% e', '中文租约', 'lease%2Fid', ' with spaces ',
  ]) {
    const url = leaseProtocolUrlV2(leaseId);
    assert.equal(url.startsWith('captraw://lease/'), true);
    assert.equal(parseLeaseProtocolUrlV2(url), leaseId, url);
  }
  assert.equal(leaseProtocolUrlV2('a/b?c#d'), 'captraw://lease/a%2Fb%3Fc%23d');
  for (const bad of ['', '   ', '.', '..', null, 7]) {
    assert.throws(() => leaseProtocolUrlV2(bad), TypeError);
  }
  for (const bad of [
    '', 'not a url', 'http://lease/id', 'captraw://preview/id',
    'captraw://lease', 'captraw://lease/', 'captraw://lease/a/b',
    'captraw://lease/id?x=1', 'captraw://lease/id#fragment',
    'captraw://user@lease/id', 'captraw://lease:80/id',
    'captraw://lease/%E0%A4%A', 'captraw://lease/.', 'captraw://lease/..',
    'captraw://lease/%2e%2e', 'captraw://other/id', null, 42,
  ]) {
    assert.equal(parseLeaseProtocolUrlV2(bad), null, String(bad));
  }
});

test('lease registry validates metadata and enforces unique live leaseIds', () => {
  assert.throws(() => new RenderV2LeaseProtocol(null), TypeError);
  const protocol = new RenderV2LeaseProtocol(async () => sampleBytes());
  const lease = baseLease();
  assert.equal(protocol.registerLease(lease), lease);
  assert.equal(protocol.hasLease('lease-base-1'), true);
  assert.equal(protocol.registeredCount(), 1);
  assert.throws(() => protocol.registerLease(lease), ProtocolValidationError);
  assert.throws(() => protocol.registerLease(baseLease({rowBytes: 63})),
    ProtocolValidationError);
  assert.equal(protocol.unregisterLease('lease-base-1'), true);
  assert.equal(protocol.unregisterLease('lease-base-1'), false);
  assert.equal(protocol.hasLease('lease-base-1'), false);
  protocol.registerLease(baseLease({leaseId: 'lease-a'}));
  protocol.registerLease(baseLease({leaseId: 'lease-b'}));
  protocol.clear();
  assert.equal(protocol.registeredCount(), 0);
});

test('protocol returns octet-stream bytes for a registered lease', async () => {
  const lease = baseLease();
  const readIds = [];
  const protocol = new RenderV2LeaseProtocol(async (leaseId) => {
    readIds.push(leaseId);
    return sampleBytes(9);
  });
  protocol.registerLease(lease);
  const response = await protocol.handle({
    url: leaseProtocolUrlV2(lease.leaseId), method: 'GET',
  });
  assert.equal(response.status, 200);
  assert.equal(response.headers.get('content-type'), 'application/octet-stream');
  assert.equal(response.headers.get('cache-control'), 'no-store');
  assert.equal(response.headers.get('content-length'), '512');
  assert.equal(response.headers.get('access-control-allow-origin'), '*');
  assert.equal(response.headers.get('x-captraw-lease-error'), null);
  const bytes = new Uint8Array(await response.arrayBuffer());
  assert.equal(bytes.byteLength, 512);
  assert.equal(bytes[0], 9);
  assert.equal(bytes[511], 9);
  assert.deepEqual(readIds, ['lease-base-1']);

  const fromStringRequest = await protocol.handle(
    leaseProtocolUrlV2(lease.leaseId));
  assert.equal(fromStringRequest.status, 200);
  assert.equal((await fromStringRequest.arrayBuffer()).byteLength, 512);
  assert.equal(readIds.length, 2);
});

test('protocol rejects invalid URL/method/unregistered leases without reading', async () => {
  const reads = [];
  const protocol = new RenderV2LeaseProtocol(async (leaseId) => {
    reads.push(leaseId);
    return sampleBytes();
  });
  const lease = baseLease();
  protocol.registerLease(lease);

  for (const request of [null, 42, 'not-a-lease-url']) {
    const response = await protocol.handle(request);
    assert.equal(response.status, 400);
    assert.equal(response.headers.get('x-captraw-lease-error'), null);
    assert.equal((await response.json()).error.code, 'invalid_lease_url');
  }
  const post = await protocol.handle({
    url: leaseProtocolUrlV2(lease.leaseId), method: 'post',
  });
  assert.equal(post.status, 405);
  assert.equal((await post.json()).error.code, 'method_not_allowed');
  assert.equal(post.headers.get('x-captraw-lease-error'), null);

  const unknownUrl = leaseProtocolUrlV2('lease-unknown');
  const missing = await protocol.handle({url: unknownUrl});
  assert.equal(missing.status, 404);
  assert.equal(missing.headers.get('x-captraw-lease-error'), 'lease_not_found');
  const missingBody = await missing.json();
  assert.equal(missingBody.error.code, 'lease_not_found');
  assert.equal(missingBody.error.message.includes('lease-unknown'), true);
  assert.equal(reads.length, 0);
});

test('protocol maps transport failures and length mismatches to lease errors', async () => {
  for (const [code, status] of [
    ['lease_expired', 410],
    ['lease_not_found', 404],
    ['lease_io_error', 502],
  ]) {
    const protocol = new RenderV2LeaseProtocol(async () => {
      throw Object.assign(new Error('read failed'), {code});
    });
    const lease = baseLease();
    protocol.registerLease(lease);
    const response = await protocol.handle(leaseProtocolUrlV2(lease.leaseId));
    assert.equal(response.status, status);
    assert.equal(response.headers.get('x-captraw-lease-error'), code);
    const body = await response.json();
    assert.equal(body.error.code, code);
  }
  {
    const protocol = new RenderV2LeaseProtocol(async () => new Uint8Array(511));
    const lease = baseLease();
    protocol.registerLease(lease);
    const response = await protocol.handle(leaseProtocolUrlV2(lease.leaseId));
    assert.equal(response.status, 502);
    assert.equal(response.headers.get('x-captraw-lease-error'), 'lease_io_error');
    assert.equal((await response.json()).error.code, 'lease_io_error');
  }
  {
    const protocol = new RenderV2LeaseProtocol(async () => {
      throw new Error('unexpected');
    });
    const lease = baseLease();
    protocol.registerLease(lease);
    const response = await protocol.handle(leaseProtocolUrlV2(lease.leaseId));
    assert.equal(response.status, 502);
    assert.equal((await response.json()).error.code, 'lease_io_error');
  }
});

test('fetch adapter reads bytes through the protocol handler', async () => {
  const lease = baseLease();
  const protocol = new RenderV2LeaseProtocol(async () => sampleBytes(11));
  protocol.registerLease(lease);
  const seen = [];
  const fetchImpl = async (url, init) => {
    seen.push({url, method: init?.method});
    return protocol.handle({url, method: init?.method ?? 'GET'});
  };
  const read = createFetchLeaseReadV2(fetchImpl);
  const bytes = await readLeaseBytesV2(lease, read);
  assert.equal(bytes.byteLength, 512);
  assert.equal(bytes[0], 11);
  assert.equal(seen.length, 1);
  assert.equal(seen[0].url, leaseProtocolUrlV2(lease.leaseId));
  assert.equal(seen[0].method, undefined);
  assert.equal(isRenderV2LeaseErrorCode('lease_expired'), true);
  assert.equal(isRenderV2LeaseErrorCode('other'), false);
});

test('fetch adapter preserves lease error codes from header or status', async () => {
  const lease = baseLease();
  const makeProtocol = (read) => {
    const protocol = new RenderV2LeaseProtocol(read);
    protocol.registerLease(lease);
    return protocol;
  };
  for (const [code, status] of [
    ['lease_expired', 410],
    ['lease_not_found', 404],
    ['lease_io_error', 502],
  ]) {
    const protocol = makeProtocol(async () => {
      throw Object.assign(new Error('x'), {code});
    });
    const read = createFetchLeaseReadV2((url, init) => protocol.handle(url));
    await assert.rejects(readLeaseBytesV2(lease, read), (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.code, code);
      return true;
    });
  }
  const unregisteredRead = createFetchLeaseReadV2(
    (url) => makeProtocol(async () => sampleBytes()).handle(url));
  await assert.rejects(
    readLeaseBytesV2(baseLease({leaseId: 'lease-not-registered'}), unregisteredRead),
    (error) => {
      assert.equal(error instanceof RenderV2LeaseReadError, true);
      assert.equal(error.code, 'lease_not_found');
      return true;
    });

  const statusOnly = createFetchLeaseReadV2(async () =>
    new Response('oops', {status: 500}));
  await assert.rejects(readLeaseBytesV2(lease, statusOnly), (error) => {
    assert.equal(error instanceof RenderV2LeaseReadError, true);
    assert.equal(error.code, 'lease_io_error');
    assert.equal(error.message, 'lease lease-base-1: HTTP 500');
    return true;
  });
  const headerPriority = createFetchLeaseReadV2(async () =>
    new Response(JSON.stringify({error: {message: 'body message'}}), {
      status: 404,
      headers: {'x-captraw-lease-error': 'lease_expired'},
    }));
  await assert.rejects(readLeaseBytesV2(lease, headerPriority), (error) => {
    assert.equal(error instanceof RenderV2LeaseReadError, true);
    assert.equal(error.code, 'lease_expired');
    assert.equal(error.message, 'body message');
    return true;
  });
  const network = new Error('network down');
  const failingFetch = createFetchLeaseReadV2(async () => { throw network; });
  await assert.rejects(readLeaseBytesV2(lease, failingFetch), (error) => {
    assert.equal(error instanceof RenderV2LeaseReadError, true);
    assert.equal(error.code, 'lease_io_error');
    assert.equal(error.originalError, network);
    return true;
  });
});

test('consumer reads through the protocol, then unregister makes URL unavailable', async () => {
  const ackCalls = [];
  const client = new RenderV2Client(async (method, params) => {
    assert.equal(method, 'frame.ack');
    ackCalls.push({...params});
    return {leaseId: params.leaseId, acknowledged: true};
  });
  const protocol = new RenderV2LeaseProtocol(async () => sampleBytes(4));
  const lease = baseLease({leaseId: 'lease/with?chars#%'});
  protocol.registerLease(lease);
  const fetchImpl = (url, init) => protocol.handle({url, method: init?.method ?? 'GET'});
  const read = createFetchLeaseReadV2(fetchImpl);
  const consumer = new RenderV2LeaseConsumer(client, read);
  const result = await consumer.useLease(lease, async (bytes, parsed) => {
    assert.equal(bytes.byteLength, 512);
    assert.equal(bytes[0], 4);
    assert.equal(parsed, lease);
    assert.equal(ackCalls.length, 0);
    return 'shown';
  });
  assert.equal(result, 'shown');
  assert.equal(ackCalls.length, 1);
  assert.equal(protocol.hasLease(lease.leaseId), true);
  assert.equal(protocol.unregisterLease(lease.leaseId), true);
  await assert.rejects(readLeaseBytesV2(lease, read), (error) => {
    assert.equal(error instanceof RenderV2LeaseReadError, true);
    assert.equal(error.code, 'lease_not_found');
    return true;
  });
});
