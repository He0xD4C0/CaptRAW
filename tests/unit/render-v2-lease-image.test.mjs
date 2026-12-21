// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {createRenderV2ImageData, decodeRenderV2Lease, presentRenderV2Frame} from '../../apps/desktop/src/lib/renderV2LeaseImage.ts';

const rgba8 = (overrides = {}) => ({
  width: 2, height: 2, rowBytes: 8, encoding: 'rgba8', colorSpace: 'srgb', ...overrides,
});
const half = (overrides = {}) => ({
  width: 2, height: 1, rowBytes: 16, encoding: 'rgba16float-le', colorSpace: 'display-p3',
  ...overrides,
});
const lease = (overrides = {}) => ({
  leaseId: 'lease-fit-1', sessionId: 'session-ui-1', generation: 1, kind: 'fit',
  role: 'base', x: 0, y: 0, width: 1, height: 1, rowBytes: 4,
  encoding: 'rgba8', colorSpace: 'srgb', ...overrides,
});

test('rgba8 copies exact pixels into an independent renderer buffer', () => {
  const bytes = Uint8Array.from([1, 2, 3, 4, 250, 128, 64, 0, 9, 8, 7, 6, 5, 4, 3, 2]);
  const decoded = decodeRenderV2Lease(rgba8(), bytes);
  assert.equal(decoded.encoding, 'rgba8');
  assert.equal(decoded.colorSpace, 'srgb');
  assert.equal(decoded.width, 2);
  assert.equal(decoded.height, 2);
  assert.ok(decoded.data instanceof Uint8ClampedArray);
  assert.deepEqual(Array.from(decoded.data), Array.from(bytes));
  bytes[0] = 99;
  assert.equal(decoded.data[0], 1);
});

test('rgba8 supports a subarray view and rejects malformed dimensions/length', () => {
  const wrapped = Uint8Array.from([99, 98, 1, 2, 3, 4, 97]);
  const decoded = decodeRenderV2Lease(rgba8({width: 1, height: 1, rowBytes: 4}), wrapped.subarray(2, 6));
  assert.deepEqual(Array.from(decoded.data), [1, 2, 3, 4]);
  for (const bad of [
    rgba8({width: 0}), rgba8({height: -1}), rgba8({width: 1.5}),
    rgba8({rowBytes: 7}), rgba8({colorSpace: 'display-p3'}),
    rgba8({encoding: 'bgra8'}),
  ]) {
    assert.throws(() => decodeRenderV2Lease(bad, new Uint8Array(16)),
      error => error instanceof TypeError || error instanceof RangeError);
  }
  assert.throws(() => decodeRenderV2Lease(rgba8(), new Uint8Array(15)), /length 15, expected 16/);
  assert.throws(() => decodeRenderV2Lease(rgba8(), new Uint8Array(17)), /length 17, expected 16/);
  assert.throws(() => decodeRenderV2Lease(rgba8(), new Uint16Array(8)), TypeError);
});

test('display-p3 half float little-endian bits decode to typed values', () => {
  // (1, -1, 0, 1) and (0.5, -2, 65504, -0)
  const bits = [0x3c00, 0xbc00, 0x0000, 0x3c00, 0x3800, 0xc000, 0x7bff, 0x8000];
  const bytes = new Uint8Array(bits.length * 2);
  const view = new DataView(bytes.buffer);
  bits.forEach((value, index) => view.setUint16(index * 2, value, true));
  const decoded = decodeRenderV2Lease(half(), bytes);
  assert.equal(decoded.encoding, 'rgba16float-le');
  assert.equal(decoded.colorSpace, 'display-p3');
  assert.ok(decoded.data instanceof Float16Array);
  assert.deepEqual(Array.from(decoded.data), [1, -1, 0, 1, 0.5, -2, 65504, -0]);
  bytes.fill(0);
  assert.equal(decoded.data[0], 1);
  assert.equal(Object.is(decoded.data[7], -0), true);
});

test('float rejects srgb and validates framing', () => {
  for (const colorSpace of ['srgb']) {
    assert.throws(() => decodeRenderV2Lease(half({colorSpace}), new Uint8Array(16)), /color conversion/);
  }
  assert.throws(() => decodeRenderV2Lease(half({rowBytes: 15}), new Uint8Array(16)), /rowBytes/);
  assert.throws(() => decodeRenderV2Lease(half(), new Uint8Array(15)), /length 15, expected 16/);
  assert.throws(() => decodeRenderV2Lease(half(), new Uint8Array(17)), /length 17, expected 16/);
  assert.throws(() => decodeRenderV2Lease(
    half({width: Number.MAX_SAFE_INTEGER, height: 2, rowBytes: 8}), new Uint8Array(0)),
  /exceeds safe integer/);
});

test('display-p3-linear encodes RGB with sRGB transfer, keeping alpha/non-finite', () => {
  const values = new Float16Array([0.5, -0.5, 0.001, 1, 2, NaN, -0.001, 0]);
  const bytes = new Uint8Array(values.length * 2);
  const view = new DataView(bytes.buffer);
  new Uint16Array(values.buffer).forEach((bits, index) => view.setUint16(index * 2, bits, true));
  const decoded = decodeRenderV2Lease(half({colorSpace: 'display-p3-linear'}), bytes);
  assert.equal(decoded.colorSpace, 'display-p3');
  const encode = value => Math.abs(value) <= 0.0031308
    ? 12.92 * value
    : Math.sign(value) * (1.055 * Math.pow(Math.abs(value), 1 / 2.4) - 0.055);
  const expected = new Float16Array([
    encode(values[0]), encode(values[1]), encode(values[2]), values[3],
    encode(values[4]), values[5], encode(values[6]), 0,
  ]);
  for (let i = 0; i < expected.length; i++) {
    if (Number.isNaN(expected[i])) assert.equal(Number.isNaN(decoded.data[i]), true);
    else assert.equal(decoded.data[i], expected[i], `channel ${i}`);
  }
});

test('rec709-linear converts primaries to Display-P3 before transfer', () => {
  const values = new Float16Array([
    1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 0.5, 0.25, 0.125, 1,
  ]);
  const bytes = new Uint8Array(values.length * 2);
  const view = new DataView(bytes.buffer);
  new Uint16Array(values.buffer).forEach((bits, index) => view.setUint16(index * 2, bits, true));
  const decoded = decodeRenderV2Lease(half({width: 4, height: 1, rowBytes: 32,
    colorSpace: 'rec709-linear'}), bytes);
  assert.equal(decoded.colorSpace, 'display-p3');
  const expected = new Float16Array([
    0.9174875573251657, 0.20028680774084695, 0.1385605912111142, 1,
    0.45840159019103005, 0.9852645833250543, 0.2982947078334584, 1,
    0, 0, 0.9595880266758098, 1,
    0.7053294763691517, 0.5452100727743595, 0.4106509430336216, 1,
  ]);
  assert.deepEqual(Array.from(decoded.data), Array.from(expected));
});

test('rec709-linear propagates non-finite values and preserves extended negative/HDR RGB', () => {
  const values = new Float16Array([NaN, 0, 0, 1, Infinity, 0, 0, 1, -0.5, 0, 0, 1, 2, 0, 0, 1]);
  const bytes = new Uint8Array(32);
  const view = new DataView(bytes.buffer);
  new Uint16Array(values.buffer).forEach((bits, index) => view.setUint16(index * 2, bits, true));
  const decoded = decodeRenderV2Lease(half({width: 4, height: 1, rowBytes: 32,
    colorSpace: 'rec709-linear'}), bytes);
  assert.equal(decoded.colorSpace, 'display-p3');
  assert.equal(decoded.data[3], 1);
  assert.equal(decoded.data.subarray(0, 3).every(Number.isNaN), true);
  assert.equal(decoded.data[7], 1);
  assert.deepEqual(Array.from(decoded.data.subarray(4, 7)), [Infinity, Infinity, Infinity]);
  for (const index of [8, 9, 10]) {
    assert.equal(Number.isFinite(decoded.data[index]), true);
    assert.equal(decoded.data[index] < 0, true);
  }
  assert.equal(decoded.data[11], 1);
  assert.equal(decoded.data[12] > 1, true);
  assert.equal(decoded.data[13] > 0, true);
  assert.equal(decoded.data[14] > 0, true);
  assert.equal(decoded.data[15], 1);
});

test('float decode preserves non-finite half values without clamping', () => {
  const bytes = new Uint8Array(8);
  const view = new DataView(bytes.buffer);
  const bits = [0x7e00, 0x7c00, 0xfc00, 0x3c00];
  bits.forEach((value, index) => view.setUint16(index * 2, value, true));
  const decoded = decodeRenderV2Lease(half({width: 1, height: 1, rowBytes: 8}), bytes);
  assert.equal(Number.isNaN(decoded.data[0]), true);
  assert.equal(decoded.data[1], Infinity);
  assert.equal(decoded.data[2], -Infinity);
  assert.equal(decoded.data[3], 1);
});

test('ImageData adapter selects srgb bytes or display-p3 float16 settings', () => {
  const created = [];
  class FakeImageData {
    constructor(data, width, height, settings) {
      Object.assign(this, {data, width, height, settings});
      created.push(this);
    }
  }
  const bytes = decodeRenderV2Lease(rgba8({width: 1, height: 1, rowBytes: 4}),
    Uint8Array.from([1, 2, 3, 255]));
  const byteImage = createRenderV2ImageData(bytes, FakeImageData);
  assert.equal(byteImage.width, 1);
  assert.equal(byteImage.height, 1);
  assert.equal(byteImage.data, bytes.data);
  assert.deepEqual(byteImage.settings, {colorSpace: 'srgb'});

  const halfBytes = new Uint8Array(16);
  const view = new DataView(halfBytes.buffer);
  [0x3c00, 0xbc00, 0x0000, 0x3c00].forEach((value, index) =>
    view.setUint16(index * 2, value, true));
  const hdr = decodeRenderV2Lease(half(), halfBytes);
  const floatImage = createRenderV2ImageData(hdr, FakeImageData);
  assert.equal(floatImage.width, 2);
  assert.equal(floatImage.height, 1);
  assert.equal(floatImage.data, hdr.data);
  assert.deepEqual(floatImage.settings, {colorSpace: 'display-p3', pixelFormat: 'rgba-float16'});
  assert.equal(created.length, 2);
  assert.throws(() => createRenderV2ImageData(bytes, undefined), /constructor is unavailable/);
  assert.throws(() => createRenderV2ImageData(bytes, null), /constructor is unavailable/);
});

test('present commits after acknowledgement and never draws when ack fails', async () => {
  const events = [];
  const baseLease = lease({width: 1, height: 1, rowBytes: 4});
  const bundle = {
    terminal: {leases: [baseLease]}, result: {},
    leases: [{lease: baseLease, bytes: Uint8Array.from([5, 6, 7, 255])}],
  };
  class FakeImageData {
    constructor(data, width, height, settings) {
      Object.assign(this, {data, width, height, settings});
    }
  }
  const canvas = {
    width: 99, height: 98,
    getContext(id, settings) {
      assert.equal(id, '2d');
      assert.deepEqual(settings, {colorSpace: 'srgb'});
      return {putImageData(image, x, y) {
        assert.deepEqual(events, ['ack']);
        events.push('put');
        assert.equal(image.width, 1);
        assert.equal(canvas.width, 1);
        assert.equal(canvas.height, 1);
        assert.equal(x, 0);
        assert.equal(y, 0);
      }};
    },
  };
  await presentRenderV2Frame(bundle, canvas, async value => {
    assert.equal(value, bundle);
    events.push('ack');
  }, FakeImageData);
  assert.deepEqual(events, ['ack', 'put']);

  events.length = 0;
  const untouched = {width: 77, height: 76, getContext() {
    return {putImageData() { events.push('put'); }};
  }};
  await assert.rejects(presentRenderV2Frame(bundle, untouched, async () => {
    events.push('ack');
    throw new Error('ack failed');
  }, FakeImageData), /ack failed/);
  assert.deepEqual(events, ['ack']);
  assert.equal(untouched.width, 77);
  assert.equal(untouched.height, 76);
});

test('present rejects missing base/context/decode before calling acknowledge', async () => {
  const leaseBase = lease({width: 1, height: 1, rowBytes: 4});
  const bundle = {
    terminal: {leases: [leaseBase]}, result: {},
    leases: [{lease: leaseBase, bytes: Uint8Array.from([1, 2, 3, 4])}],
  };
  let acks = 0;
  const ack = async () => { ++acks; };
  const noBase = {...bundle, leases: [{lease: {...leaseBase, role: 'mask'}, bytes: bundle.leases[0].bytes}]};
  await assert.rejects(presentRenderV2Frame(noBase, {}, ack, class {}), /no base lease/);
  const noContext = {width: 3, height: 3, getContext() { return null; }};
  await assert.rejects(presentRenderV2Frame(bundle, noContext, ack, class {}), /context is unavailable/);
  const badBytes = {...bundle, leases: [{lease: leaseBase, bytes: new Uint8Array(3)}]};
  await assert.rejects(presentRenderV2Frame(badBytes, noContext, ack, class {}), /length 3, expected 4/);
  assert.equal(acks, 0);
});

test('present requests the float16 display-p3 context for half-float leases', async () => {
  const h = half({width: 1, height: 1, rowBytes: 8, role: 'base'});
  const raw = new Uint8Array(8);
  const view = new DataView(raw.buffer);
  view.setUint16(0, 0x3c00, true);
  view.setUint16(2, 0xbc00, true);
  view.setUint16(4, 0x3800, true);
  view.setUint16(6, 0, true);
  const bundle = {terminal: {leases: [h]}, result: {}, leases: [{lease: h, bytes: raw}]};
  class FakeImageData {
    constructor(data, width, height, settings) {
      Object.assign(this, {data, width, height, settings});
    }
  }
  let seen = null, drawn = null;
  const canvas = {width: 9, height: 9, getContext(id, settings) {
    seen = {id, settings};
    return {putImageData(image) { drawn = image; }};
  }};
  let acked = false;
  await presentRenderV2Frame(bundle, canvas, async () => { acked = true; }, FakeImageData);
  assert.equal(acked, true);
  assert.deepEqual(seen, {id: '2d', settings: {colorSpace: 'display-p3', colorType: 'float16'}});
  assert.deepEqual(drawn.settings, {colorSpace: 'display-p3', pixelFormat: 'rgba-float16'});
  assert.deepEqual(Array.from(drawn.data), [1, -1, 0.5, 0]);
});

test('present rejects a reused canvas whose actual context differs before ack or draw', async () => {
  const h = half({width: 1, height: 1, rowBytes: 8, role: 'base'});
  const raw = new Uint8Array(8);
  const bundle = {terminal: {leases: [h]}, result: {}, leases: [{lease: h, bytes: raw}]};
  class FakeImageData {
    constructor(data, width, height, settings) {
      Object.assign(this, {data, width, height, settings});
    }
  }
  const canvas = {width: 7, height: 7, getContext() {
    return {
      putImageData() { assert.fail('must not draw into a mismatched context'); },
      getContextAttributes() { return {colorSpace: 'srgb', colorType: 'unorm8'}; },
    };
  }};
  let acked = false;
  await assert.rejects(
    presentRenderV2Frame(bundle, canvas, async () => { acked = true; }, FakeImageData),
    /use a fresh canvas/,
  );
  assert.equal(acked, false);
  assert.equal(canvas.width, 7);
  assert.equal(canvas.height, 7);
});
