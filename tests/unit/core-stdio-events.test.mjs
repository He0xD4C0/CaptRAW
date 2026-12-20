// SPDX-License-Identifier: GPL-3.0-or-later
// Cross-language Core JSONL probe -> TypeScript protocol contract check.
// Set CAPTRAW_RPC_STDIO_PROBE to a built captraw_rpc_stdio_probe binary.
// Without it these tests skip, matching the repository's optional-fixture style.
import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {existsSync, readFileSync} from 'node:fs';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {
  parseRenderIntentResultV2,
  parseRenderEventV2,
  parseFrameAckResultV2,
} from '../../packages/contracts/render-v2.ts';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const probe = process.env.CAPTRAW_RPC_STDIO_PROBE;
const probeAvailable = Boolean(probe && existsSync(probe));
const skip = probeAvailable
  ? false
  : 'CAPTRAW_RPC_STDIO_PROBE is not set to a built captraw_rpc_stdio_probe binary';
const dataRoot = join(repoRoot, 'core/rpc/tests/data');

function runProbe(args, fixture) {
  const result = spawnSync(probe, ['--session', 'probe-session', ...args], {
    input: readFileSync(join(dataRoot, fixture)),
    encoding: 'utf8',
    timeout: 10000,
  });
  assert.equal(result.error, undefined);
  assert.equal(result.status, 0, `probe stderr: ${result.stderr}`);
  assert.equal(result.stderr, '');
  return result.stdout;
}

function jsonLines(stdout) {
  assert.equal(stdout.includes('\r'), false, 'Core output must use LF only');
  assert.equal(stdout.endsWith('\n'), true);
  const lines = stdout.slice(0, -1).split('\n').map(line => JSON.parse(line));
  return lines;
}

test('real Core probe responses and render.superseded parse with TS contracts', {skip}, () => {
  const lines = jsonLines(runProbe(['--simulate-start'], 'stdio_probe_supersede_input.jsonl'));
  assert.equal(lines.length, 3);
  assert.equal(lines[0].id, 'probe-intent-1');
  assert.equal(lines[1].id, 'probe-intent-2');
  const first = parseRenderIntentResultV2(lines[0].result);
  const second = parseRenderIntentResultV2(lines[1].result);
  assert.equal(first.sessionId, 'probe-session');
  assert.equal(first.generation, 1);
  assert.equal(second.sessionId, 'probe-session');
  assert.equal(second.generation, 2);

  const event = parseRenderEventV2(lines[2]);
  assert.equal(event.event, 'render.superseded');
  assert.equal(event.sessionId, 'probe-session');
  assert.equal(event.generation, 1);
  assert.equal(event.supersededBy, 2);
  assert.equal(event.kind, 'fit');
  assert.equal(event.jobId, 'core-job-1');
  assert.equal('leaseId' in event, false);
  assert.equal('leases' in event, false);
});

test('default diagnostic probe emits no superseded event without a running job', {skip}, () => {
  const lines = jsonLines(runProbe([], 'stdio_probe_supersede_input.jsonl'));
  assert.equal(lines.length, 2);
  assert.equal(lines.some(line => line.event === 'render.superseded'), false);
  assert.equal(parseRenderIntentResultV2(lines[0].result).generation, 1);
  assert.equal(parseRenderIntentResultV2(lines[1].result).generation, 2);
});

test('real Core probe error envelope remains a protocol error line', {skip}, () => {
  const lines = jsonLines(runProbe([], 'stdio_probe_input.jsonl'));
  assert.equal(lines.length, 2);
  assert.equal(lines[0].id, 'probe-intent');
  assert.equal(parseRenderIntentResultV2(lines[0].result).generation, 1);
  assert.equal(lines[1].id, 'probe-bad');
  assert.equal(lines[1].error.code, 'unknown_method');
  assert.equal('result' in lines[1], false);
});

test('simulated renderer failures emit parseable render.error events', {skip}, () => {
  const lines = jsonLines(runProbe(['--simulate-fail'], 'stdio_probe_supersede_input.jsonl'));
  assert.equal(lines.length, 4);
  assert.equal(parseRenderIntentResultV2(lines[0].result).generation, 1);
  assert.equal(parseRenderIntentResultV2(lines[2].result).generation, 2);
  const first = parseRenderEventV2(lines[1]);
  assert.equal(first.event, 'render.error');
  assert.equal(first.sessionId, 'probe-session');
  assert.equal(first.generation, 1);
  assert.equal(first.kind, 'fit');
  assert.equal(first.jobId, 'core-job-1');
  assert.equal(first.code, 'diagnostic_error');
  assert.equal(first.message, 'simulated renderer failure');
  assert.equal(first.retryable, false);
  const second = parseRenderEventV2(lines[3]);
  assert.equal(second.event, 'render.error');
  assert.equal(second.generation, 2);
  assert.equal(second.jobId, 'core-job-2');
});

test('simulated renderer completion emits parseable render.terminal leases', {skip}, () => {
  const lines = jsonLines(runProbe(['--simulate-terminal'], 'stdio_probe_supersede_input.jsonl'));
  assert.equal(lines.length, 4);
  assert.equal(parseRenderIntentResultV2(lines[0].result).generation, 1);
  assert.equal(parseRenderIntentResultV2(lines[2].result).generation, 2);
  for (const [index, line] of [[1, lines[1]], [3, lines[3]]]) {
    const event = parseRenderEventV2(line);
    const generation = index === 1 ? 1 : 2;
    assert.equal(event.event, 'render.terminal');
    assert.equal(event.sessionId, 'probe-session');
    assert.equal(event.generation, generation);
    assert.equal(event.kind, 'fit');
    assert.equal(event.jobId, `core-job-${generation}`);
    assert.equal(event.fullWidth, 2);
    assert.equal(event.fullHeight, 2);
    assert.equal(event.leases.length, 1);
    const lease = event.leases[0];
    assert.equal(lease.role, 'base');
    assert.equal(lease.sessionId, 'probe-session');
    assert.equal(lease.generation, generation);
    assert.equal(lease.kind, 'fit');
    assert.equal(lease.width, 2);
    assert.equal(lease.height, 2);
    assert.equal(lease.rowBytes, 8);
    assert.equal(lease.encoding, 'rgba8');
    assert.equal(lease.colorSpace, 'srgb');
    assert.equal(typeof lease.leaseId, 'string');
    assert.equal(lease.leaseId.length > 0, true);
  }
});

test('scripted frame.ack acknowledges the deterministic lease after each terminal', {skip}, () => {
  const lines = jsonLines(runProbe(['--simulate-terminal'], 'stdio_probe_terminal_ack_input.jsonl'));
  assert.equal(lines.length, 6);
  for (const [generation, base] of [[1, 0], [2, 3]]) {
    assert.equal(parseRenderIntentResultV2(lines[base].result).generation, generation);
    const event = parseRenderEventV2(lines[base + 1]);
    assert.equal(event.event, 'render.terminal');
    assert.equal(event.generation, generation);
    assert.equal(event.leases.length, 1);
    assert.equal(event.leases[0].leaseId, `lease-${generation}`);
    const ack = parseFrameAckResultV2(lines[base + 2].result);
    assert.equal(ack.acknowledged, true);
    assert.equal(lines[base + 2].id, `probe-ack-${generation}`);
    if (generation === 1) assert.equal(lines[base + 3].id, 'probe-intent-2');
  }
});
