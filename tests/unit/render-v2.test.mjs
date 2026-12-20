// SPDX-License-Identifier: GPL-3.0-or-later
// Source-only unit contract: imports the TypeScript contract directly (Node 26
// strips types). No @captraw/* build artifacts, npm install or native engine.
import test from 'node:test';
import assert from 'node:assert/strict';
import {
  PROTOCOL_MAJOR, ProtocolValidationError,
  DISPLAY_COLOR_SPACES_V2, OUTPUT_PREVIEW_COLOR_SPACES_V2, RENDER_PRIORITIES_V2,
  FRAME_LEASE_ROLES_V2, FRAME_FORMATS_V2, FRAME_ENCODINGS_V2, FRAME_COLOR_SPACES_V2,
  HISTOGRAM_CHANNELS_V2, HISTOGRAM_BINS_V2,
  parseRenderIntentV2, isRenderIntentV2,
  parseRenderIntentResultV2, isRenderIntentResultV2,
  parseFrameLeaseV2, isFrameLeaseV2,
  parseFrameAckV2, isFrameAckV2,
  parseFrameAckResultV2, isFrameAckResultV2,
  parseRenderEventV2, isRenderEventV2,
  streamKeyV2, isStaleGeneration, shouldPublish,
} from '../../packages/contracts/render-v2.ts';

const histogram = (counts = []) => Array.from({length: HISTOGRAM_CHANNELS_V2}, (_, channel) =>
  Array.from({length: HISTOGRAM_BINS_V2}, (_, bin) => counts[(channel * HISTOGRAM_BINS_V2 + bin) % counts.length] ?? 0));

const intent = (overrides = {}) => ({
  sessionId: 'session-scan-1',
  generation: 7,
  adjustments: {
    exposure: 0.35, contrast: 12, masks: [], crop: null,
    futureUnknownGroup: {model: 'vendor-v9', parameters: [1, 2, {nested: true}]},
  },
  view: {kind: 'fit'},
  displayColorSpace: 'display-p3',
  ...overrides,
});

const detailIntent = (overrides = {}) => intent({
  generation: 8,
  view: {kind: 'detail', x: 120, y: 80, width: 1024, height: 768},
  artProfile: 'Adobe Standard',
  layers: {mask: true, luminance: false, sampling: true},
  maskId: 'mask-17',
  priority: 'detail',
  outputPreview: 'adobe-rgb',
  ...overrides,
});

const lease = (overrides = {}) => ({
  leaseId: 'lease-17',
  sessionId: 'session-scan-1',
  generation: 7,
  kind: 'fit',
  role: 'base',
  x: 0, y: 0, width: 640, height: 360, rowBytes: 640 * 4,
  encoding: 'rgba8',
  colorSpace: 'srgb',
  ...overrides,
});

const baseFloatLease = (overrides = {}) => lease({
  leaseId: 'lease-18',
  generation: 8,
  kind: 'detail',
  role: 'base',
  x: 120, y: 80, width: 257, height: 129, rowBytes: 257 * 8,
  encoding: 'rgba16float-le',
  colorSpace: 'display-p3',
  histogram: histogram([0, 4, 17, 255]),
  ...overrides,
});

const maskLease = (overrides = {}) => lease({
  leaseId: 'lease-mask-18',
  generation: 8,
  kind: 'detail',
  role: 'mask',
  x: 120, y: 80, width: 64, height: 48, rowBytes: 64 * 4,
  maskId: 'mask-17',
  ...overrides,
});

const luminanceLease = (overrides = {}) => lease({
  leaseId: 'lease-luminance-18',
  generation: 8,
  kind: 'detail',
  role: 'luminance',
  x: 120, y: 80, width: 64, height: 48, rowBytes: 64 * 4,
  ...overrides,
});

const linearLease = (overrides = {}) => lease({
  leaseId: 'lease-linear-18',
  generation: 8,
  kind: 'detail',
  role: 'linear',
  x: 0, y: 0, width: 128, height: 72, rowBytes: 128 * 8,
  encoding: 'rgba16float-le',
  colorSpace: 'display-p3',
  outputProfile: 'adobe-rgb',
  ...overrides,
});

const terminalEvent = (overrides = {}) => ({
  event: 'render.terminal',
  sessionId: 'session-scan-1',
  generation: 7,
  jobId: 'job-42',
  kind: 'fit',
  fullWidth: 8256,
  fullHeight: 5504,
  leases: [lease()],
  ...overrides,
});

const multiTerminal = (overrides = {}) => terminalEvent({
  event: 'render.terminal',
  sessionId: 'session-scan-1',
  generation: 8,
  jobId: 'job-43',
  kind: 'detail',
  fullWidth: 8256,
  fullHeight: 5504,
  leases: [baseFloatLease(), maskLease(), luminanceLease(), linearLease()],
  elapsedMs: 42.5,
  curveHistogram: [0, 0.25, 0.5, 1],
  trace: {stopWaitMs: 1.2, rtMs: 30, floatConvertMs: 2, floatWriteMs: 3, pngMs: 0, histMs: 0.4, totalMs: 40},
  ...overrides,
});

const errorEvent = (overrides = {}) => ({
  event: 'render.error',
  sessionId: 'session-scan-1',
  generation: 7,
  jobId: 'job-42',
  code: 'decode-failed',
  message: '源文件解码失败',
  ...overrides,
});

const supersededEvent = (overrides = {}) => ({
  event: 'render.superseded',
  sessionId: 'session-scan-1',
  generation: 7,
  jobId: 'job-42',
  kind: 'fit',
  supersededBy: 8,
  ...overrides,
});

function expectInvalid(run, pattern) {
  assert.throws(run, error => {
    assert.ok(error instanceof ProtocolValidationError, `expected ProtocolValidationError, got ${error}`);
    assert.equal(error.name, 'ProtocolValidationError');
    if (pattern !== undefined) assert.match(error.message, pattern);
    return true;
  });
}

test('protocol major is 2 and contract constants cover streams, roles and formats', () => {
  assert.equal(PROTOCOL_MAJOR, 2);
  assert.deepEqual(DISPLAY_COLOR_SPACES_V2, ['srgb', 'display-p3', 'display-p3-linear', 'rec709-linear']);
  assert.deepEqual(OUTPUT_PREVIEW_COLOR_SPACES_V2, ['srgb', 'adobe-rgb', 'prophoto-rgb', 'display-p3', 'rec2020']);
  assert.deepEqual(RENDER_PRIORITIES_V2, ['interactive', 'detail', 'background']);
  assert.deepEqual(FRAME_LEASE_ROLES_V2, ['base', 'mask', 'luminance', 'linear']);
  assert.deepEqual(FRAME_ENCODINGS_V2, ['rgba8', 'rgba16float-le']);
  assert.deepEqual(FRAME_COLOR_SPACES_V2, ['srgb', 'display-p3', 'display-p3-linear', 'rec709-linear']);
  assert.deepEqual(FRAME_FORMATS_V2.rgba8, {bytesPerPixel: 4, colorSpaces: ['srgb']});
  assert.deepEqual(FRAME_FORMATS_V2['rgba16float-le'], {
    bytesPerPixel: 8, colorSpaces: ['display-p3', 'display-p3-linear', 'rec709-linear'],
  });
  assert.equal(HISTOGRAM_CHANNELS_V2, 3);
  assert.equal(HISTOGRAM_BINS_V2, 256);
  assert.equal(streamKeyV2('a', 'fit'), '["a","fit"]');
  assert.notEqual(streamKeyV2('a', 'fit'), streamKeyV2('a', 'detail'));
});

test('valid fit and detail intents parse unchanged and keep every adjustment key', () => {
  const fit = intent();
  const before = JSON.stringify(fit);
  const parsedFit = parseRenderIntentV2(fit);
  assert.equal(parsedFit, fit);
  assert.deepEqual(parsedFit, JSON.parse(before));
  assert.deepEqual(Object.keys(parsedFit.adjustments), Object.keys(fit.adjustments));
  assert.deepEqual(parsedFit.adjustments.futureUnknownGroup, fit.adjustments.futureUnknownGroup);
  assert.equal(JSON.stringify(fit), before);
  assert.equal(isRenderIntentV2(fit), true);

  const detail = detailIntent();
  const parsedDetail = parseRenderIntentV2(detail);
  assert.equal(parsedDetail, detail);
  assert.deepEqual(parsedDetail.view, {kind: 'detail', x: 120, y: 80, width: 1024, height: 768});
  assert.deepEqual(parsedDetail.layers, {mask: true, luminance: false, sampling: true});
  assert.equal(parsedDetail.outputPreview, 'adobe-rgb');

  for (const displayColorSpace of DISPLAY_COLOR_SPACES_V2) {
    assert.equal(isRenderIntentV2(intent({displayColorSpace})), true, displayColorSpace);
  }
  for (const outputPreview of OUTPUT_PREVIEW_COLOR_SPACES_V2) {
    assert.equal(isRenderIntentV2(intent({outputPreview})), true, outputPreview);
  }
  for (const priority of RENDER_PRIORITIES_V2) {
    assert.equal(isRenderIntentV2(intent({priority})), true, priority);
  }
  assert.equal(isRenderIntentV2(intent({generation: Number.MAX_SAFE_INTEGER})), true);
  assert.equal(isRenderIntentV2(intent({view: {kind: 'detail', x: 0, y: 0, width: 1, height: 1}})), true);
  assert.equal(isRenderIntentV2(intent({artProfile: 'Standard', maskId: 'm1', layers: {}})), true);
});

test('unknown adjustments are opaque and never stripped; unknown envelope fields are rejected', () => {
  const adjustments = {
    exposure: 1.25,
    unknownTopLevel: ['a', 'b'],
    custom: {deep: {value: null, list: [0, -1.5, 'x']}},
  };
  const value = intent({adjustments});
  const parsed = parseRenderIntentV2(value);
  assert.equal(parsed.adjustments, adjustments);
  assert.deepEqual(Object.keys(parsed.adjustments), ['exposure', 'unknownTopLevel', 'custom']);
  assert.deepEqual(parsed.adjustments, {
    exposure: 1.25,
    unknownTopLevel: ['a', 'b'],
    custom: {deep: {value: null, list: [0, -1.5, 'x']}},
  });

  const withUnknownEnvelope = intent();
  withUnknownEnvelope.exposure = 1.25;
  expectInvalid(() => parseRenderIntentV2(withUnknownEnvelope), /render\.intent\.exposure/);
});

test('intent validation rejects missing required fields with readable paths', () => {
  for (const key of ['sessionId', 'generation', 'adjustments', 'view', 'displayColorSpace']) {
    const missing = intent();
    delete missing[key];
    expectInvalid(() => parseRenderIntentV2(missing), new RegExp(`render\\.intent\\.${key}`));
  }
  for (const value of [null, [], 'intent', 7, true]) {
    expectInvalid(() => parseRenderIntentV2(value), /JSON 对象/);
  }
});

test('intent validation rejects empty ids, invalid adjustments and bad optional fields', () => {
  for (const sessionId of ['', '   ', null, 1, {}]) {
    expectInvalid(() => parseRenderIntentV2(intent({sessionId})), /sessionId.*非空字符串/);
  }
  for (const adjustments of [null, [], 'exposure', 1, true, undefined]) {
    expectInvalid(() => parseRenderIntentV2(intent({adjustments})), /adjustments/);
  }
  for (const artProfile of ['', '  ', null, 5]) {
    expectInvalid(() => parseRenderIntentV2(intent({artProfile})), /artProfile.*非空字符串/);
  }
  for (const maskId of ['', '  ', null, 5]) {
    expectInvalid(() => parseRenderIntentV2(intent({maskId})), /maskId.*非空字符串/);
  }
  for (const layers of [null, [], 'mask', {mask: 'yes'}, {luminance: 1}, {sampling: null}]) {
    expectInvalid(() => parseRenderIntentV2(intent({layers})), /layers/);
  }
  expectInvalid(() => parseRenderIntentV2(intent({layers: {previous: true}})), /layers\.previous/);
  for (const displayColorSpace of ['adobe-rgb', 'rec2020', 'sRGB', '', null, 5]) {
    expectInvalid(() => parseRenderIntentV2(intent({displayColorSpace})), /displayColorSpace/);
  }
  for (const outputPreview of ['rec709-linear', 'display-p3-linear', 'ADOBE-RGB', 'linear', '', null, 5]) {
    expectInvalid(() => parseRenderIntentV2(intent({outputPreview})), /outputPreview/);
  }
  for (const priority of ['export', 'urgent', 'INTERACTIVE', null]) {
    expectInvalid(() => parseRenderIntentV2(intent({priority})), /priority/);
  }
});

test('generation must be a positive safe integer', () => {
  const invalid = [0, -0, -1, -100, 1.5, 0.1, Number.NaN, Infinity, -Infinity, 2 ** 53, Number.MAX_SAFE_INTEGER + 1, '7', null, true];
  for (const generation of invalid) {
    expectInvalid(() => parseRenderIntentV2(intent({generation})), /generation.*安全整数/);
  }
});

test('detail view requires a bounded region and fit carries no region', () => {
  for (const key of ['x', 'y', 'width', 'height']) {
    const view = detailIntent().view;
    delete view[key];
    expectInvalid(() => parseRenderIntentV2(intent({view})), new RegExp(`view\\.${key}`));
  }
  for (const [key, invalid] of Object.entries({
    x: [-1, 1.5, Number.NaN, 2 ** 53, '0', null],
    y: [-1, 0.5, Infinity, 2 ** 53, '0', null],
    width: [0, -1, 1.5, Number.NaN, 2 ** 53, '4', null],
    height: [0, -10, 0.5, Infinity, 2 ** 53, '4', null],
  })) {
    for (const value of invalid) {
      const base = key === 'x' || key === 'y' ? intent({view: {kind: 'detail', x: 4, y: 5, width: 50, height: 40}}) : detailIntent();
      const view = {...base.view, [key]: value};
      expectInvalid(() => parseRenderIntentV2(intent({view})), new RegExp(`view\\.${key}`));
    }
  }
  expectInvalid(() => parseRenderIntentV2(intent({view: null})), /view/);
  expectInvalid(() => parseRenderIntentV2(intent({view: []})), /view/);
  expectInvalid(() => parseRenderIntentV2(intent({view: {kind: 'region', x: 0, y: 0, width: 10, height: 10}})), /view\.kind/);
  expectInvalid(() => parseRenderIntentV2(intent({view: {kind: 'fit', x: 0, y: 0, width: 10, height: 10}})), /view\.x/);
});

test('render.intent result keeps v1 artProfile/lensStatus/geometry information', () => {
  const full = {
    sessionId: 'session-scan-1',
    generation: 41,
    artProfile: 'Adobe Standard',
    lensStatus: {
      cameraMake: 'Nikon', cameraModel: 'D850', lens: 'AF-S NIKKOR 24-70mm f/2.8E ED VR',
      distortion: true, vignette: true, ca: true, reason: '',
    },
    geometry: {
      rotation: 0, angle: 0, flipHorizontal: false, flipVertical: false,
      sourceFlipHorizontal: false, sourceFlipVertical: false,
    },
  };
  assert.equal(parseRenderIntentResultV2(full), full);
  assert.equal(isRenderIntentResultV2(full), true);
  const minimal = {sessionId: 'session-scan-1', generation: 1, artProfile: ''};
  assert.equal(parseRenderIntentResultV2(minimal), minimal);
  assert.equal(isRenderIntentResultV2(minimal), true);

  for (const key of ['sessionId', 'generation', 'artProfile']) {
    const missing = {...full};
    delete missing[key];
    expectInvalid(() => parseRenderIntentResultV2(missing), new RegExp(`render\\.intent\\.result\\.${key}`));
  }
  for (const sessionId of ['', ' ', null]) {
    expectInvalid(() => parseRenderIntentResultV2({...full, sessionId}), /result\.sessionId/);
  }
  for (const generation of [0, -1, 1.5, 2 ** 53, '41']) {
    expectInvalid(() => parseRenderIntentResultV2({...full, generation}), /result\.generation/);
  }
  for (const artProfile of [null, 5, {}, []]) {
    expectInvalid(() => parseRenderIntentResultV2({...full, artProfile}), /result\.artProfile.*字符串/);
  }
  for (const lensStatus of [null, [], 'status', 5]) {
    expectInvalid(() => parseRenderIntentResultV2({...full, lensStatus}), /result\.lensStatus.*JSON 对象/);
  }
  for (const geometry of [null, [], 'geometry', 5]) {
    expectInvalid(() => parseRenderIntentResultV2({...full, geometry}), /result\.geometry.*JSON 对象/);
  }
  expectInvalid(() => parseRenderIntentResultV2({...full, lease: {}}), /result\.lease/);
  for (const value of [null, [], 'result', 1]) {
    expectInvalid(() => parseRenderIntentResultV2(value), /JSON 对象/);
  }
});

test('frame leases accept base/mask/luminance/linear roles and keep role-specific fields', () => {
  const rgb = lease();
  const parsedRgb = parseFrameLeaseV2(rgb);
  assert.equal(parsedRgb, rgb);
  assert.deepEqual(parsedRgb, {
    leaseId: 'lease-17', sessionId: 'session-scan-1', generation: 7, kind: 'fit', role: 'base',
    x: 0, y: 0, width: 640, height: 360, rowBytes: 2560, encoding: 'rgba8', colorSpace: 'srgb',
  });
  assert.equal(isFrameLeaseV2(rgb), true);

  const floatBase = baseFloatLease();
  assert.equal(parseFrameLeaseV2(floatBase), floatBase);
  assert.equal(floatBase.histogram.length, 3);
  assert.equal(floatBase.histogram[0].length, 256);

  const maskWithId = maskLease();
  const parsedMask = parseFrameLeaseV2(maskWithId);
  assert.equal(parsedMask, maskWithId);
  assert.equal(parsedMask.maskId, 'mask-17');
  const maskWithoutId = maskLease();
  delete maskWithoutId.maskId;
  assert.equal(isFrameLeaseV2(maskWithoutId), true);
  assert.equal(parseFrameLeaseV2(maskWithoutId), maskWithoutId);

  const luminance = luminanceLease();
  assert.equal(parseFrameLeaseV2(luminance), luminance);
  const linear = linearLease({histogram: histogram([1, 2, 3])});
  const parsedLinear = parseFrameLeaseV2(linear);
  assert.equal(parsedLinear, linear);
  assert.equal(parsedLinear.outputProfile, 'adobe-rgb');
  assert.equal(parsedLinear.histogram, linear.histogram);
  for (const outputProfile of OUTPUT_PREVIEW_COLOR_SPACES_V2) {
    assert.equal(isFrameLeaseV2(linearLease({outputProfile})), true, outputProfile);
  }

  for (const colorSpace of FRAME_FORMATS_V2.rgba8.colorSpaces) {
    assert.equal(isFrameLeaseV2(lease({colorSpace})), true, colorSpace);
  }
  for (const colorSpace of FRAME_FORMATS_V2['rgba16float-le'].colorSpaces) {
    assert.equal(isFrameLeaseV2(baseFloatLease({colorSpace})), true, colorSpace);
  }
});

test('frame lease rejects role-specific field misuse', () => {
  for (const role of ['frame', 'attachment', 'Base', '', null, undefined]) {
    const candidate = lease();
    if (role === undefined) delete candidate.role;
    else candidate.role = role;
    expectInvalid(() => parseFrameLeaseV2(candidate), /frame\.lease\.role/);
  }
  for (const role of ['base', 'luminance', 'linear']) {
    const base = role === 'linear' ? linearLease() : lease({role, rowBytes: role === 'linear' ? 128 * 8 : 640 * 4});
    if (role === 'luminance') Object.assign(base, {leaseId: 'lease-luminance-1', encoding: 'rgba8', colorSpace: 'srgb', rowBytes: 640 * 4});
    if (role === 'linear') Object.assign(base, {leaseId: 'lease-linear-1', width: 640, height: 360, rowBytes: 640 * 8});
    expectInvalid(() => parseFrameLeaseV2({...base, maskId: 'mask-17'}), /maskId.*仅 role=mask/);
  }
  expectInvalid(() => parseFrameLeaseV2(maskLease({maskId: ''})), /maskId.*非空字符串/);
  expectInvalid(() => parseFrameLeaseV2(maskLease({maskId: '  '})), /maskId.*非空字符串/);
  expectInvalid(() => parseFrameLeaseV2(maskLease({maskId: null})), /maskId/);
  for (const candidate of [lease(), maskLease(), luminanceLease()]) {
    expectInvalid(() => parseFrameLeaseV2({...candidate, outputProfile: 'adobe-rgb'}), /outputProfile.*仅 role=linear/);
  }
  for (const outputProfile of ['linear', 'rec709-linear', 'ADOBE-RGB', '', null, 5]) {
    expectInvalid(() => parseFrameLeaseV2(linearLease({outputProfile})), /outputProfile/);
  }
});

test('frame lease rejects missing required fields', () => {
  for (const key of ['leaseId', 'sessionId', 'generation', 'kind', 'role', 'x', 'y', 'width', 'height', 'rowBytes', 'encoding', 'colorSpace']) {
    const missing = lease();
    delete missing[key];
    expectInvalid(() => parseFrameLeaseV2(missing), new RegExp(`frame\\.lease\\.${key}`));
  }
  for (const value of [null, [], 'lease', 7]) {
    expectInvalid(() => parseFrameLeaseV2(value), /JSON 对象/);
  }
});

test('frame lease rejects bad ids, generations, kinds and geometry', () => {
  for (const leaseId of ['', '  ', null, 7]) {
    expectInvalid(() => parseFrameLeaseV2(lease({leaseId})), /leaseId.*非空字符串/);
  }
  for (const sessionId of ['', ' ', null, 7]) {
    expectInvalid(() => parseFrameLeaseV2(lease({sessionId})), /sessionId.*非空字符串/);
  }
  for (const generation of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '7']) {
    expectInvalid(() => parseFrameLeaseV2(lease({generation})), /generation.*安全整数/);
  }
  for (const kind of ['before', 'thumbnail', 'FIT', '', null]) {
    expectInvalid(() => parseFrameLeaseV2(lease({kind})), /kind.*fit 或 detail/);
  }
  for (const invalid of [-1, 0.5, Number.NaN, 2 ** 53, '0']) {
    expectInvalid(() => parseFrameLeaseV2(lease({x: invalid})), /frame\.lease\.x/);
    expectInvalid(() => parseFrameLeaseV2(lease({y: invalid})), /frame\.lease\.y/);
  }
  for (const invalid of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '640']) {
    expectInvalid(() => parseFrameLeaseV2(lease({width: invalid})), /frame\.lease\.width/);
    expectInvalid(() => parseFrameLeaseV2(lease({height: invalid})), /frame\.lease\.height/);
  }
});

test('frame lease enforces encoding/colorSpace compatibility and tight rowBytes', () => {
  for (const encoding of ['png', 'rgb24', 'rgba16float-be', 'RGBA8', '', null]) {
    expectInvalid(() => parseFrameLeaseV2(lease({encoding})), /encoding/);
  }
  for (const colorSpace of ['rec2020', 'adobe-rgb', 'linear', '', null]) {
    expectInvalid(() => parseFrameLeaseV2(lease({colorSpace})), /colorSpace/);
  }
  expectInvalid(() => parseFrameLeaseV2(lease({colorSpace: 'display-p3'})), /encoding rgba8 不接受 display-p3/);
  expectInvalid(() => parseFrameLeaseV2(baseFloatLease({colorSpace: 'srgb'})), /encoding rgba16float-le 不接受 srgb/);

  for (const rowBytes of [0, -2560, 2559, 2561, 5120, 2560.5, Number.NaN, 2 ** 53, '2560']) {
    expectInvalid(() => parseFrameLeaseV2(lease({rowBytes})), /rowBytes/);
  }
  expectInvalid(() => parseFrameLeaseV2(baseFloatLease({rowBytes: 257 * 8 - 8})), /rowBytes.*期望 2056/);
  expectInvalid(() => parseFrameLeaseV2(baseFloatLease({rowBytes: 257 * 8 + 1})), /rowBytes/);

  // width * bytesPerPixel and rowBytes * height must both stay safe integers.
  expectInvalid(() => parseFrameLeaseV2(lease({width: 2 ** 51, rowBytes: 2 ** 52})), /frame\.lease\.width/);
  expectInvalid(() => parseFrameLeaseV2(lease({width: 2 ** 26, height: 2 ** 26, rowBytes: 2 ** 28})), /frame\.lease\.height/);
});

test('histogram arrays are bounded to 3 channels of 256 non-negative integer counts', () => {
  const channel = (value = 0) => Array.from({length: 256}, () => value);
  assert.equal(isFrameLeaseV2(lease({histogram: [channel(0), channel(1), channel(2)]})), true);
  assert.equal(isFrameLeaseV2(lease({histogram: histogram([1, 2, 3])})), true);

  for (const bad of [null, 'histogram', {}, [channel(), channel()], [channel(), channel(), channel(), channel()]]) {
    const candidate = {...lease(), histogram: bad};
    expectInvalid(() => parseFrameLeaseV2(candidate), /histogram/);
  }
  const badChannel = [
    channel().slice(0, 255),
    [...channel(), 0],
    null,
    'bins',
  ];
  for (const bins of badChannel) {
    expectInvalid(() => parseFrameLeaseV2(lease({histogram: [bins, channel(), channel()]})), /histogram\[0\]/);
  }
  for (const count of [-1, 1.5, Number.NaN, Infinity, 2 ** 53, '3', null]) {
    const bins = channel();
    bins[255] = count;
    expectInvalid(() => parseFrameLeaseV2(lease({histogram: [bins, channel(), channel()]})), /histogram\[0\]\[255\]/);
  }
  const sparse = channel();
  delete sparse[17];
  expectInvalid(() => parseFrameLeaseV2(lease({histogram: [sparse, channel(), channel()]})), /histogram\[0\]\[17\]/);
});

test('a frame lease never accepts pixel payloads or unreviewed fields', () => {
  for (const extra of ['pixels', 'pixelData', 'data', 'bytes', 'buffer', 'imageUrl', 'extra']) {
    expectInvalid(() => parseFrameLeaseV2({...lease(), [extra]: [0, 0, 0, 255]}), new RegExp(`frame\\.lease\\.${extra}`));
  }
  const withBase64 = lease();
  withBase64.base64 = 'AAAA';
  expectInvalid(() => parseFrameLeaseV2(withBase64), /frame\.lease\.base64/);
});

test('frame.ack and its result validate the lease identity and acknowledgement', () => {
  const ack = {leaseId: 'lease-17', sessionId: 'session-scan-1', generation: 7};
  assert.equal(parseFrameAckV2(ack), ack);
  assert.equal(isFrameAckV2(ack), true);
  for (const key of ['leaseId', 'sessionId', 'generation']) {
    const missing = {...ack};
    delete missing[key];
    expectInvalid(() => parseFrameAckV2(missing), new RegExp(`frame\\.ack\\.${key}`));
  }
  for (const leaseId of ['', ' ', null]) expectInvalid(() => parseFrameAckV2({...ack, leaseId}), /leaseId/);
  for (const sessionId of ['', ' ', null]) expectInvalid(() => parseFrameAckV2({...ack, sessionId}), /sessionId/);
  for (const generation of [0, -1, 1.5, 2 ** 53, '7']) {
    expectInvalid(() => parseFrameAckV2({...ack, generation}), /generation/);
  }
  expectInvalid(() => parseFrameAckV2({...ack, pixels: [1, 2, 3, 4]}), /frame\.ack\.pixels/);
  for (const value of [null, [], 'ack']) expectInvalid(() => parseFrameAckV2(value), /JSON 对象/);
  assert.equal(isFrameAckV2({...ack, generation: 0}), false);

  for (const acknowledged of [true, false]) {
    const result = {leaseId: 'lease-17', acknowledged};
    assert.equal(parseFrameAckResultV2(result), result);
    assert.equal(isFrameAckResultV2(result), true);
  }
  assert.equal(isFrameAckResultV2({leaseId: 'lease-17'}), false);
  assert.equal(isFrameAckResultV2({leaseId: 'lease-17', acknowledged: 'true'}), false);
  assert.equal(isFrameAckResultV2({leaseId: '', acknowledged: true}), false);
  assert.equal(isFrameAckResultV2({leaseId: 'lease-17', acknowledged: true, extra: 1}), false);
  assert.equal(isFrameAckResultV2(null), false);
});

test('terminal events require full geometry and exactly one base lease', () => {
  const event = terminalEvent();
  const parsed = parseRenderEventV2(event);
  assert.equal(parsed, event);
  assert.deepEqual(parsed.leases, [lease()]);
  assert.equal(isRenderEventV2(event), true);

  for (const key of ['event', 'sessionId', 'generation', 'jobId', 'kind', 'fullWidth', 'fullHeight', 'leases']) {
    const missing = terminalEvent();
    delete missing[key];
    expectInvalid(() => parseRenderEventV2(missing), key === 'event' ? /event/ : new RegExp(`render\\.terminal\\.${key}`));
  }
  for (const jobId of ['', '  ', null]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({jobId})), /jobId.*非空字符串/);
  }
  for (const kind of ['before', 'region', '', null]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({kind})), /render\.terminal\.kind/);
  }
  for (const full of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '8256', null]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({fullWidth: full})), /fullWidth/);
    expectInvalid(() => parseRenderEventV2(terminalEvent({fullHeight: full})), /fullHeight/);
  }
  expectInvalid(() => parseRenderEventV2(terminalEvent({lease: lease()})), /render\.terminal\.lease/);
  for (const leases of [null, {}, 'leases', [], [null]]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({leases})), /leases/);
  }
  expectInvalid(() => parseRenderEventV2(terminalEvent({leases: [maskLease({generation: 7, kind: 'fit'})]})), /leases.*恰好包含一个 role=base/);
  expectInvalid(() => parseRenderEventV2(terminalEvent({leases: [lease(), lease({leaseId: 'lease-2'})]})), /leases\[1\]\.role.*只能包含一个 role=base/);
  expectInvalid(() => parseRenderEventV2(terminalEvent({extra: true})), /render\.terminal\.extra/);
});

test('terminal events accept v1-style multi-attachment frames: base, mask, luminance and linear', () => {
  const event = multiTerminal();
  const parsed = parseRenderEventV2(event);
  assert.equal(parsed, event);
  assert.deepEqual(parsed.leases.map(item => item.role), ['base', 'mask', 'luminance', 'linear']);
  assert.equal(parsed.leases[1].maskId, 'mask-17');
  assert.equal(parsed.leases[3].outputProfile, 'adobe-rgb');
  assert.equal(parsed.leases[0].encoding, 'rgba16float-le');
  assert.equal(parsed.leases[0].colorSpace, 'display-p3');
  assert.equal(parsed.leases[3].encoding, 'rgba16float-le');
  assert.equal(parsed.elapsedMs, 42.5);
  assert.deepEqual(parsed.curveHistogram, [0, 0.25, 0.5, 1]);
  assert.deepEqual(parsed.trace, event.trace);
  assert.equal(isRenderEventV2(event), true);

  // base need not be the first array element, and optional attachments may be omitted.
  const reordered = multiTerminal({leases: [maskLease(), linearLease(), baseFloatLease()]});
  assert.equal(parseRenderEventV2(reordered), reordered);
  const baseOnly = terminalEvent({event: 'render.terminal', leases: [lease()]});
  assert.equal(parseRenderEventV2(baseOnly), baseOnly);

  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), maskLease(), maskLease({leaseId: 'lease-mask-2'})]})), /leases\[2\]\.role.*mask.*重复/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), luminanceLease(), luminanceLease({leaseId: 'lease-luminance-2'})]})), /leases\[2\]\.role.*luminance.*重复/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), linearLease(), linearLease({leaseId: 'lease-linear-2'})]})), /leases\[2\]\.role.*linear.*重复/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), lease({generation: 8, kind: 'detail'})]})), /leases\[1\]\.role.*base/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease({role: 'overlay'})]})), /leases\[0\]\.role/);
  // A bad inner lease reports the indexed path.
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), maskLease({maskId: ''})]})), /leases\[1\]\.maskId.*非空字符串/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({leases: [baseFloatLease(), linearLease({outputProfile: 'linear'})]})), /leases\[1\]\.outputProfile/);
});

test('every lease must match the terminal event session, generation and kind', () => {
  expectInvalid(() => parseRenderEventV2(multiTerminal({
    leases: [baseFloatLease(), maskLease({sessionId: 'other'})],
  })), /leases\[1\]\.sessionId.*一致/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({
    leases: [baseFloatLease(), luminanceLease({generation: 9})],
  })), /leases\[1\]\.generation.*一致/);
  expectInvalid(() => parseRenderEventV2(multiTerminal({
    leases: [baseFloatLease(), linearLease({kind: 'fit'})],
  })), /leases\[1\]\.kind.*一致/);
  expectInvalid(() => parseRenderEventV2(terminalEvent({
    generation: 8, kind: 'fit', jobId: 'job-43', leases: [lease({generation: 8, kind: 'detail'})],
  })), /leases\[0\]\.kind.*一致/);
});

test('terminal optional elapsedMs, curveHistogram and trace are strictly validated', () => {
  for (const elapsedMs of [0, 0.5, 1234.75]) {
    assert.equal(isRenderEventV2(terminalEvent({elapsedMs})), true, String(elapsedMs));
  }
  for (const elapsedMs of [-1, -0.1, Number.NaN, Infinity, -Infinity, '5', null, {}]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({elapsedMs})), /elapsedMs.*有限非负数/);
  }

  for (const curveHistogram of [null, [], [0, 0.5, 1, 3.25]]) {
    assert.equal(isRenderEventV2(terminalEvent({curveHistogram})), true);
  }
  for (const curveHistogram of ['curve', {}, 5, [-1], [Number.NaN], [Infinity], ['1'], [null]]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({curveHistogram})), /curveHistogram/);
  }

  for (const trace of [{}, {stopWaitMs: 0, rtMs: 12.5, customMetric: 3}]) {
    assert.equal(isRenderEventV2(terminalEvent({trace})), true);
  }
  for (const trace of [null, [], 'trace', 5]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({trace})), /trace.*JSON 对象/);
  }
  for (const metric of [-1, Number.NaN, Infinity, -Infinity, '2', null, {}, []]) {
    expectInvalid(() => parseRenderEventV2(terminalEvent({trace: {rtMs: metric}})), /trace\.rtMs.*有限非负数/);
  }
  expectInvalid(() => parseRenderEventV2(terminalEvent({trace: {stopWaitMs: 1, bad: -2}})), /trace\.bad/);
});

test('render.error is a terminal failure without any lease or partial frame', () => {
  const minimal = errorEvent();
  assert.equal(parseRenderEventV2(minimal), minimal);
  assert.equal(isRenderEventV2(minimal), true);
  const detailed = errorEvent({kind: 'detail', retryable: false});
  assert.equal(parseRenderEventV2(detailed), detailed);
  assert.equal(isRenderEventV2(errorEvent({retryable: true})), true);

  for (const key of ['event', 'sessionId', 'generation', 'jobId', 'code', 'message']) {
    const missing = errorEvent();
    delete missing[key];
    expectInvalid(() => parseRenderEventV2(missing), key === 'event' ? /event/ : new RegExp(`render\\.error\\.${key}`));
  }
  for (const code of ['', '  ', null, 5]) expectInvalid(() => parseRenderEventV2(errorEvent({code})), /code.*非空字符串/);
  for (const message of ['', '  ', null, 5]) expectInvalid(() => parseRenderEventV2(errorEvent({message})), /message.*非空字符串/);
  for (const kind of ['before', 'region', null]) expectInvalid(() => parseRenderEventV2(errorEvent({kind})), /render\.error\.kind/);
  for (const retryable of ['yes', 1, null]) expectInvalid(() => parseRenderEventV2(errorEvent({retryable})), /retryable/);
  expectInvalid(() => parseRenderEventV2(errorEvent({lease: lease()})), /render\.error\.lease/);
  expectInvalid(() => parseRenderEventV2(errorEvent({leases: [lease()]})), /render\.error\.leases/);
});

test('render.superseded names a strictly newer generation and carries no lease', () => {
  const event = supersededEvent();
  assert.equal(parseRenderEventV2(event), event);
  assert.equal(isRenderEventV2(event), true);
  assert.equal(isRenderEventV2(supersededEvent({kind: 'detail', supersededBy: 9})), true);

  for (const key of ['event', 'sessionId', 'generation', 'jobId', 'kind', 'supersededBy']) {
    const missing = supersededEvent();
    delete missing[key];
    expectInvalid(() => parseRenderEventV2(missing), key === 'event' ? /event/ : new RegExp(`render\\.superseded\\.${key}`));
  }
  for (const supersededBy of [7, 6, 0, -1, 1.5, Number.NaN, 2 ** 53, '8']) {
    expectInvalid(() => parseRenderEventV2(supersededEvent({supersededBy})), /supersededBy/);
  }
  for (const kind of ['before', 'region', '', null]) {
    expectInvalid(() => parseRenderEventV2(supersededEvent({kind})), /render\.superseded\.kind/);
  }
  expectInvalid(() => parseRenderEventV2(supersededEvent({lease: lease()})), /render\.superseded\.lease/);
  expectInvalid(() => parseRenderEventV2(supersededEvent({leases: [lease()]})), /render\.superseded\.leases/);
});

test('unknown event names are rejected', () => {
  for (const event of ['render.frame', 'render.done', 'preview', 'error', '', null, undefined]) {
    const candidate = terminalEvent();
    if (event === undefined) delete candidate.event;
    else candidate.event = event;
    expectInvalid(() => parseRenderEventV2(candidate), /event/);
  }
  for (const value of [null, [], 'render.terminal', 1]) {
    expectInvalid(() => parseRenderEventV2(value), /JSON 对象/);
  }
});

test('isStaleGeneration keeps per-stream numeric strictly-increasing semantics', () => {
  const cases = [
    [null, 1, false],
    [undefined, 1, false],
    [5, 6, false],
    [5, 5, true],
    [5, 4, true],
    [1, 2, false],
    [Number.MAX_SAFE_INTEGER - 1, Number.MAX_SAFE_INTEGER, false],
    [Number.MAX_SAFE_INTEGER, Number.MAX_SAFE_INTEGER, true],
  ];
  for (const [latestAccepted, candidate, stale] of cases) {
    assert.equal(isStaleGeneration(latestAccepted, candidate), stale, `${latestAccepted} -> ${candidate}`);
  }
  for (const candidate of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '1', null, undefined]) {
    expectInvalid(() => isStaleGeneration(5, candidate), /candidate|generation/);
  }
  for (const latestAccepted of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '5']) {
    expectInvalid(() => isStaleGeneration(latestAccepted, 5), /latestAccepted/);
  }

  let latest = null;
  const accepted = [];
  for (const candidate of [3, 4, 4, 2, 5]) {
    if (isStaleGeneration(latest, candidate)) continue;
    accepted.push(candidate);
    latest = candidate;
  }
  assert.deepEqual(accepted, [3, 4, 5]);
});

const watermarksMap = entries => new Map(entries.map(([sessionId, kind, generation]) => [streamKeyV2(sessionId, kind), generation]));
const watermarksRecord = entries => Object.fromEntries(entries.map(([sessionId, kind, generation]) => [streamKeyV2(sessionId, kind), generation]));
const streamFrame = (sessionId, kind, generation) => ({sessionId, kind, generation});

test('shouldPublish keys watermarks by session and view stream', () => {
  const entries = [
    ['session-scan-1', 'fit', 7],
    ['session-scan-1', 'detail', 8],
    ['session-other', 'fit', 7],
  ];
  for (const watermarks of [watermarksMap(entries), watermarksRecord(entries)]) {
    // fit g7 and detail g8 are independent streams and both publish.
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 7)), true);
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 8)), true);
    // Cross-session frames with the same generation/kind never publish.
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-2', 'fit', 7)), false);
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-2', 'detail', 8)), false);
    // A session's own streams do not leak into other sessions.
    assert.equal(shouldPublish(watermarks, streamFrame('session-other', 'fit', 7)), true);
    assert.equal(shouldPublish(watermarks, streamFrame('session-other', 'detail', 8)), false);
    // Unknown/absent streams return false.
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 8)), false);
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 7)), false);
    // Rollback and unaccepted forward generations return false.
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 6)), false);
    assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 9)), false);
    assert.equal(shouldPublish(watermarks, streamFrame('session-other', 'fit', 8)), false);
  }
  assert.equal(shouldPublish(new Map(), streamFrame('session-scan-1', 'fit', 1)), false);
  assert.equal(shouldPublish({}, streamFrame('session-scan-1', 'fit', 1)), false);

  // One new edit may use the same generation for both fit and detail streams.
  const shared = watermarksMap([['session-scan-1', 'fit', 9], ['session-scan-1', 'detail', 9]]);
  assert.equal(shouldPublish(shared, streamFrame('session-scan-1', 'fit', 9)), true);
  assert.equal(shouldPublish(shared, streamFrame('session-scan-1', 'detail', 9)), true);
  assert.equal(shouldPublish(shared, streamFrame('session-scan-1', 'fit', 8)), false);
  assert.equal(shouldPublish(shared, streamFrame('session-scan-1', 'detail', 8)), false);

  // Frames/terminal events/leases all expose the required {sessionId, kind, generation}.
  assert.equal(shouldPublish(watermarksMap(entries), lease()), true);
  assert.equal(shouldPublish(watermarksMap(entries), multiTerminal()), true);
  assert.equal(shouldPublish(watermarksMap(entries), baseFloatLease()), true);
  assert.equal(shouldPublish(watermarksMap(entries), maskLease()), true);
});

test('shouldPublish rejects malformed frames and malformed watermark stores', () => {
  const watermarks = watermarksMap([['session-scan-1', 'fit', 7]]);
  for (const frame of [null, undefined, [], 'frame', {}, {sessionId: 'session-scan-1', kind: 'fit'},
    {sessionId: '', kind: 'fit', generation: 7}, {sessionId: '   ', kind: 'fit', generation: 7},
    {sessionId: 'session-scan-1', kind: 'before', generation: 7},
    {sessionId: 'session-scan-1', kind: 'other', generation: 7},
    {sessionId: 'session-scan-1', kind: 'fit', generation: 0},
    {sessionId: 'session-scan-1', kind: 'fit', generation: -1},
    {sessionId: 'session-scan-1', kind: 'fit', generation: 1.5},
    {sessionId: 'session-scan-1', kind: 'fit', generation: 2 ** 53},
    {sessionId: 'session-scan-1', kind: 'fit', generation: '7'},
  ]) {
    expectInvalid(() => shouldPublish(watermarks, frame), /shouldPublish\.frame/);
  }
  for (const store of [null, undefined, [], 'watermarks', 7]) {
    expectInvalid(() => shouldPublish(store, streamFrame('session-scan-1', 'fit', 7)), /shouldPublish\.watermarks/);
  }
  expectInvalid(() => shouldPublish(new Map([[7, 8]]), streamFrame('session-scan-1', 'fit', 7)), /watermarks.*字符串/);
  for (const bad of [0, -1, 1.5, Number.NaN, Infinity, 2 ** 53, '7', null]) {
    expectInvalid(() => shouldPublish(new Map([[streamKeyV2('session-scan-1', 'fit'), bad]]), streamFrame('session-scan-1', 'fit', 7)), /watermarks/);
    expectInvalid(() => shouldPublish({[streamKeyV2('session-scan-1', 'fit')]: bad}, streamFrame('session-scan-1', 'fit', 7)), /watermarks/);
  }
  // Every stream in the store is validated, even if the frame targets another stream.
  expectInvalid(() => shouldPublish(watermarksRecord([['session-scan-1', 'fit', 7], ['session-a', 'detail', 0]]), streamFrame('session-scan-1', 'fit', 7)), /watermarks.*session-a/);
  // streamKeyV2 validates its own inputs.
  for (const [sessionId, kind] of [['', 'fit'], ['  ', 'fit'], [null, 'fit'], ['s', 'before'], ['s', '']]) {
    expectInvalid(() => streamKeyV2(sessionId, kind), /streamKeyV2/);
  }
});

test('fit and detail advance independently; only the latest generation per stream publishes', () => {
  const watermarks = new Map();

  // Same new edit: both streams accept generation 7.
  for (const kind of ['fit', 'detail']) {
    const latest = watermarks.get(streamKeyV2('session-scan-1', kind));
    assert.equal(isStaleGeneration(latest, 7), false);
    watermarks.set(streamKeyV2('session-scan-1', kind), 7);
  }
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 7)), true);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 7)), true);

  // A newer edit advances only the fit stream; detail 7 remains publishable.
  assert.equal(isStaleGeneration(watermarks.get(streamKeyV2('session-scan-1', 'fit')), 8), false);
  watermarks.set(streamKeyV2('session-scan-1', 'fit'), 8);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 8)), true);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 7)), false);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 7)), true);

  // Pan/zoom detail needs a new generation in the detail stream, not in fit.
  const detailBefore = watermarks.get(streamKeyV2('session-scan-1', 'detail'));
  assert.equal(isStaleGeneration(detailBefore, 9), false);
  watermarks.set(streamKeyV2('session-scan-1', 'detail'), 9);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 9)), true);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'detail', 7)), false);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 8)), true);
  assert.equal(shouldPublish(watermarks, streamFrame('session-scan-1', 'fit', 9)), false);
  // Reusing a detail generation within the same stream is stale.
  assert.equal(isStaleGeneration(watermarks.get(streamKeyV2('session-scan-1', 'detail')), 9), true);

  const terminal = parseRenderEventV2(multiTerminal());
  // Terminal generation 8 matches fit watermark 8, but its kind is detail (watermark 9).
  assert.equal(shouldPublish(watermarks, terminal), false);
  assert.equal(shouldPublish(watermarks, terminal.leases[0]), false);
  // The same lease shape with the current detail generation publishes.
  const current = parseRenderEventV2(multiTerminal({
    generation: 9,
    jobId: 'job-44',
    leases: [baseFloatLease({generation: 9}), maskLease({generation: 9}), linearLease({generation: 9})],
  }));
  assert.equal(shouldPublish(watermarks, current), true);
  assert.equal(shouldPublish(watermarks, current.leases[0]), true);
  // A different session at the same generation/as kind never publishes.
  assert.equal(shouldPublish(watermarks, streamFrame('session-other', 'fit', 8)), false);
});
