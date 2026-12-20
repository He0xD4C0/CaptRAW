// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only JSONL engine fixture for RenderV2Engine unit tests. It is not a
// renderer and never carries pixels; it emits deterministic metadata events.
import {createInterface} from 'node:readline';

const activeLeases = new Set();
const send = (message) => { process.stdout.write(JSON.stringify(message) + '\n'); };

process.stderr.write('fake-v2-engine ready\n');

function emitTerminal(params, kind) {
  const lease = {
    leaseId: `lease-${kind}-${params.generation}`,
    sessionId: params.sessionId,
    generation: params.generation,
    kind,
    role: 'base',
    x: 0,
    y: 0,
    width: 16,
    height: 8,
    rowBytes: 64,
    encoding: 'rgba8',
    colorSpace: 'srgb',
  };
  activeLeases.add(lease.leaseId);
  return {
    event: 'render.terminal',
    sessionId: params.sessionId,
    generation: params.generation,
    jobId: `job-${kind}-${params.generation}`,
    kind,
    fullWidth: 32,
    fullHeight: 16,
    leases: [lease],
  };
}

createInterface({input: process.stdin}).on('line', (line) => {
  let request;
  try {
    request = JSON.parse(line);
  } catch {
    process.stderr.write('fake-v2-engine bad request json\n');
    return;
  }
  if (request.method === 'render.intent') {
    const params = request.params;
    const marker = params.adjustments && params.adjustments.__test;
    if (marker === 'rpc-error') {
      send({id: request.id, error: {code: 'stale_generation', message: 'fake stale'}});
      return;
    }
    if (marker === 'crash') {
      process.stderr.write('fake-v2-engine crashing\n');
      process.exit(5);
    }
    const kind = params.view.kind;
    if (marker === 'delay') {
      setTimeout(() => finishIntent(request, params, kind), 25);
    } else {
      finishIntent(request, params, kind);
    }
    return;
  }
  if (request.method === 'frame.ack') {
    const params = request.params;
    const acknowledged = activeLeases.delete(params.leaseId);
    send({id: request.id, result: {leaseId: params.leaseId, acknowledged}});
    return;
  }
  send({id: request.id, error: {code: 'unknown_method', message: 'fake unknown method'}});
}).on('close', () => { process.exit(0); });

function finishIntent(request, params, kind) {
  const marker = params.adjustments && params.adjustments.__test;
  send({
    id: request.id,
    result: {
      sessionId: params.sessionId,
      generation: params.generation,
      artProfile: '',
    },
  });
  if (marker === 'bad-event') process.stdout.write('not-json\n');
  const event = emitTerminal(params, kind);
  send(event);
  if (marker === 'duplicate-event') send(event);
}
