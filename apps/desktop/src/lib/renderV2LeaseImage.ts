// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Decodes verified v2 frame lease bytes into renderer-owned pixel arrays.
// This layer copies bytes before the caller acknowledges the lease and maps
// supported linear/half-float formats to the display-p3 canvas representation.
import type {FrameLeaseV2} from '@captraw/contracts/render-v2';
import type {RenderV2FrameBundle} from './renderV2FrameClient';

// Rec.709/sRGB linear RGB (D65) to linear Display-P3 RGB, derived from the
// CSS Color 4 linear sRGB to XYZ and XYZ to Display-P3 matrices.
const REC709_LINEAR_TO_P3 = [
  [0.8224619687143624, 0.1775380312856376, 0],
  [0.03319419885096158, 0.9668058011490382, 0],
  [0.01708263072112006, 0.07239744066396342, 0.9105199286149168],
] as const;

function encodeDisplayP3(value: number): number {
  if (!Number.isFinite(value)) return value;
  const magnitude = Math.abs(value);
  return magnitude <= 0.0031308
    ? 12.92 * value
    : Math.sign(value) * (1.055 * Math.pow(magnitude, 1 / 2.4) - 0.055);
}

export interface DecodedRenderV2Rgba8 {
  readonly encoding: 'rgba8';
  readonly colorSpace: 'srgb';
  readonly width: number;
  readonly height: number;
  readonly data: Uint8ClampedArray<ArrayBuffer>;
}
export interface DecodedRenderV2DisplayP3Float16 {
  readonly encoding: 'rgba16float-le';
  readonly colorSpace: 'display-p3';
  readonly width: number;
  readonly height: number;
  readonly data: Float16Array<ArrayBuffer>;
}
export type DecodedRenderV2Frame = DecodedRenderV2Rgba8 | DecodedRenderV2DisplayP3Float16;

export interface RenderV2ImageDataSettings {
  readonly colorSpace: 'srgb' | 'display-p3';
  readonly pixelFormat?: 'rgba-float16';
}

export type RenderV2ImageDataConstructor<T> =
  new (data: Uint8ClampedArray<ArrayBuffer> | Float16Array<ArrayBuffer>,
       width: number, height: number, settings: RenderV2ImageDataSettings) => T;

function positiveSafe(value: unknown, name: string): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value <= 0) {
    throw new TypeError(`${name} must be a positive safe integer`);
  }
  return value;
}

export function decodeRenderV2Lease(
  lease: Pick<FrameLeaseV2, 'width'|'height'|'rowBytes'|'encoding'|'colorSpace'>,
  bytes: Uint8Array,
): DecodedRenderV2Frame {
  if (!(bytes instanceof Uint8Array)) throw new TypeError('lease bytes must be a Uint8Array');
  const width = positiveSafe(lease.width, 'width');
  const height = positiveSafe(lease.height, 'height');
  const rowBytes = positiveSafe(lease.rowBytes, 'rowBytes');
  const pixels = width * height;
  if (!Number.isSafeInteger(pixels)) throw new RangeError('frame pixel count exceeds safe integer');
  if (lease.encoding === 'rgba8') {
    if (lease.colorSpace !== 'srgb') {
      throw new TypeError(`rgba8 lease requires srgb, got ${String(lease.colorSpace)}`);
    }
    if (rowBytes !== width * 4) throw new RangeError('rgba8 rowBytes must equal width * 4');
    const expected = pixels * 4;
    if (bytes.byteLength !== expected) {
      throw new RangeError(`rgba8 lease length ${bytes.byteLength}, expected ${expected}`);
    }
    const data = new Uint8ClampedArray(new ArrayBuffer(expected));
    data.set(bytes);
    return {encoding: 'rgba8', colorSpace: 'srgb', width, height, data};
  }
  if (lease.encoding === 'rgba16float-le') {
    if (lease.colorSpace === 'srgb') {
      throw new TypeError(`${String(lease.colorSpace)} requires linear color conversion before display`);
    }
    if (rowBytes !== width * 8) throw new RangeError('rgba16float-le rowBytes must equal width * 8');
    const expected = pixels * 8;
    if (bytes.byteLength !== expected) {
      throw new RangeError(`rgba16float-le lease length ${bytes.byteLength}, expected ${expected}`);
    }
    const buffer = new ArrayBuffer(expected);
    const view = new DataView(buffer);
    for (let i = 0; i < expected; i += 2) {
      view.setUint16(i, bytes[i]! | (bytes[i + 1]! << 8), true);
    }
    const data = new Float16Array(buffer);
    if (lease.colorSpace === 'display-p3-linear') {
      for (let i = 0; i < data.length; i++)
        if (i % 4 !== 3) data[i] = encodeDisplayP3(data[i]!);
    } else if (lease.colorSpace === 'rec709-linear') {
      for (let i = 0; i < data.length; i += 4) {
        const r = data[i]!, g = data[i + 1]!, b = data[i + 2]!;
        data[i] = encodeDisplayP3(
          REC709_LINEAR_TO_P3[0][0] * r + REC709_LINEAR_TO_P3[0][1] * g);
        data[i + 1] = encodeDisplayP3(
          REC709_LINEAR_TO_P3[1][0] * r + REC709_LINEAR_TO_P3[1][1] * g);
        data[i + 2] = encodeDisplayP3(
          REC709_LINEAR_TO_P3[2][0] * r + REC709_LINEAR_TO_P3[2][1] * g +
          REC709_LINEAR_TO_P3[2][2] * b);
      }
    }
    return {encoding: 'rgba16float-le', colorSpace: 'display-p3', width, height, data};
  }
  throw new TypeError(`unsupported v2 frame encoding: ${String(lease.encoding)}`);
}

// Adapters for the browser's ImageData constructor. The deployed Chromium
// accepts Float16Array with pixelFormat rgba-float16 even though the pinned
// DOM types do not declare that overload yet.
export function createRenderV2ImageData<T>(
  decoded: DecodedRenderV2Frame,
  ImageDataCtor: RenderV2ImageDataConstructor<T> | undefined =
    (globalThis as unknown as {ImageData?: RenderV2ImageDataConstructor<T>}).ImageData,
): T {
  if (typeof ImageDataCtor !== 'function') {
    throw new TypeError('ImageData constructor is unavailable');
  }
  if (decoded.encoding === 'rgba8') {
    return new ImageDataCtor(decoded.data, decoded.width, decoded.height,
      {colorSpace: 'srgb'});
  }
  return new ImageDataCtor(decoded.data, decoded.width, decoded.height,
    {colorSpace: 'display-p3', pixelFormat: 'rgba-float16'});
}

export interface RenderV2CanvasTarget<T> {
  width: number;
  height: number;
  getContext(contextId: '2d', settings?: {
    colorSpace: 'srgb' | 'display-p3';
    colorType?: 'float16';
  }): {
    putImageData(image: T, dx: number, dy: number): void;
    getContextAttributes?(): {colorSpace?: string; colorType?: string};
  } | null;
}

// Commits a decoded base lease to a 2D canvas only after every consumer ack has
// succeeded. The caller is responsible for acknowledging the bundle again if
// this function rejects before that acknowledgement (for example a missing
// base lease or unavailable 2D context).
export async function presentRenderV2Frame<T>(
  bundle: RenderV2FrameBundle,
  canvas: RenderV2CanvasTarget<T>,
  acknowledge: (bundle: RenderV2FrameBundle) => Promise<void>,
  ImageDataCtor?: RenderV2ImageDataConstructor<T>,
): Promise<T> {
  const base = bundle.leases.find(item => item.lease.role === 'base');
  if (base === undefined) throw new Error('published v2 frame has no base lease');
  const decoded = decodeRenderV2Lease(base.lease, base.bytes);
  const image = createRenderV2ImageData(decoded, ImageDataCtor);
  const context = decoded.encoding === 'rgba16float-le'
    ? canvas.getContext('2d', {colorSpace: 'display-p3', colorType: 'float16'})
    : canvas.getContext('2d', {colorSpace: 'srgb'});
  if (context === null) throw new Error('2D canvas context is unavailable');
  const attributes = context.getContextAttributes?.();
  if (attributes !== undefined) {
    const matches = decoded.encoding === 'rgba8'
      ? attributes.colorSpace === 'srgb'
      : attributes.colorSpace === 'display-p3' && attributes.colorType === 'float16';
    if (!matches) {
      throw new Error('2D canvas context color attributes do not match frame; use a fresh canvas');
    }
  }
  await acknowledge(bundle);
  canvas.width = decoded.width;
  canvas.height = decoded.height;
  context.putImageData(image, 0, 0);
  return image;
}
