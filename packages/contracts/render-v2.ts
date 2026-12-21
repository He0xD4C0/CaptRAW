// SPDX-License-Identifier: GPL-3.0-or-later
// Target Shell-Core v2 control-plane contract: RenderIntentV2 + FrameLeaseV2.
// The native engine still implements v1; this module defines and validates the
// v2 target shapes without reading or writing pixels and without a build step.
import type {EffectiveGeometry, LensProfileStatus} from './index.js';

export const PROTOCOL_MAJOR = 2;

export class ProtocolValidationError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'ProtocolValidationError';
  }
}

function reject(path: string, reason: string): never {
  throw new ProtocolValidationError(`${path}：${reason}`);
}

function isPlainRecord(value: unknown): value is Record<string, unknown> {
  if (typeof value !== 'object' || value === null) return false;
  const prototype = Object.getPrototypeOf(value);
  return prototype === Object.prototype || prototype === null;
}

function asRecord(value: unknown, path: string): Record<string, unknown> {
  if (!isPlainRecord(value)) reject(path, '必须是 JSON 对象');
  return value;
}

function onlyKeys(value: Record<string, unknown>, allowed: readonly string[], path: string): void {
  for (const key of Object.keys(value)) {
    if (!allowed.includes(key)) reject(`${path}.${key}`, '不是该协议版本允许的字段');
  }
}

function nonEmptyString(value: unknown, path: string): string {
  if (typeof value !== 'string' || value.trim().length === 0) reject(path, '必须是非空字符串');
  return value;
}

function positiveGeneration(value: unknown, path: string): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value <= 0) {
    reject(path, 'generation 必须是大于 0 的安全整数');
  }
  return value;
}

function nonNegativeSafeInteger(value: unknown, path: string): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value < 0) {
    reject(path, '必须是非负安全整数');
  }
  return value;
}

function positiveSafeInteger(value: unknown, path: string): number {
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value <= 0) {
    reject(path, '必须是大于 0 的安全整数');
  }
  return value;
}

function nonNegativeFiniteNumber(value: unknown, path: string): number {
  if (typeof value !== 'number' || !Number.isFinite(value) || value < 0) {
    reject(path, '必须是有限非负数');
  }
  return value;
}

export type DisplayColorSpaceV2 = 'srgb' | 'display-p3' | 'display-p3-linear' | 'rec709-linear';
export const DISPLAY_COLOR_SPACES_V2: readonly DisplayColorSpaceV2[] = [
  'srgb', 'display-p3', 'display-p3-linear', 'rec709-linear',
];

export type OutputPreviewColorSpaceV2 = 'srgb' | 'adobe-rgb' | 'prophoto-rgb' | 'display-p3' | 'rec2020';
export const OUTPUT_PREVIEW_COLOR_SPACES_V2: readonly OutputPreviewColorSpaceV2[] = [
  'srgb', 'adobe-rgb', 'prophoto-rgb', 'display-p3', 'rec2020',
];

export type RenderPriorityV2 = 'interactive' | 'detail' | 'background';
export const RENDER_PRIORITIES_V2: readonly RenderPriorityV2[] = ['interactive', 'detail', 'background'];

export type RenderViewKindV2 = 'fit' | 'detail';

export interface FitViewV2 {
  readonly kind: 'fit';
}

export interface DetailViewV2 {
  readonly kind: 'detail';
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

export type RenderViewV2 = FitViewV2 | DetailViewV2;

// Optional overlay/output layers requested in addition to the base render.
// `sampling` only toggles sampling mode; sample values still travel through the
// separate sampleColor / sampleLuminance / sampleCurve RPCs, not through leases.
export interface RenderLayersV2 {
  readonly mask?: boolean;
  readonly luminance?: boolean;
  readonly sampling?: boolean;
}

export interface RenderIntentV2 {
  readonly sessionId: string;
  readonly generation: number;
  // Complete adjustment snapshot. Opaque to this layer: every key, including
  // keys unknown to older readers, must be preserved and forwarded unchanged.
  readonly adjustments: Record<string, unknown>;
  readonly artProfile?: string;
  readonly view: RenderViewV2;
  readonly displayColorSpace: DisplayColorSpaceV2;
  // Target output-profile preview; carried to the client on a role="linear"
  // lease as `outputProfile`. HDR still follows adjustments.hdrEnabled.
  readonly outputPreview?: OutputPreviewColorSpaceV2;
  readonly layers?: RenderLayersV2;
  readonly maskId?: string;
  readonly priority?: RenderPriorityV2;
}

function validateView(value: unknown, path: string): void {
  const view = asRecord(value, path);
  if (view.kind === 'fit') {
    onlyKeys(view, ['kind'], path);
    return;
  }
  if (view.kind === 'detail') {
    onlyKeys(view, ['kind', 'x', 'y', 'width', 'height'], path);
    nonNegativeSafeInteger(view.x, `${path}.x`);
    nonNegativeSafeInteger(view.y, `${path}.y`);
    positiveSafeInteger(view.width, `${path}.width`);
    positiveSafeInteger(view.height, `${path}.height`);
    return;
  }
  reject(`${path}.kind`, '必须是 fit 或 detail');
}

function validateLayers(value: unknown, path: string): void {
  const layers = asRecord(value, path);
  onlyKeys(layers, ['mask', 'luminance', 'sampling'], path);
  for (const key of ['mask', 'luminance', 'sampling'] as const) {
    if (layers[key] !== undefined && typeof layers[key] !== 'boolean') {
      reject(`${path}.${key}`, '必须是布尔值');
    }
  }
}

export function parseRenderIntentV2(value: unknown): RenderIntentV2 {
  const path = 'render.intent';
  const intent = asRecord(value, path);
  onlyKeys(intent, [
    'sessionId', 'generation', 'adjustments', 'artProfile', 'view',
    'displayColorSpace', 'outputPreview', 'layers', 'maskId', 'priority',
  ], path);
  nonEmptyString(intent.sessionId, `${path}.sessionId`);
  positiveGeneration(intent.generation, `${path}.generation`);
  if (!isPlainRecord(intent.adjustments)) {
    reject(`${path}.adjustments`, '必须是完整调整对象（JSON 对象，不能是 null、数组或基本值）');
  }
  if (intent.artProfile !== undefined) nonEmptyString(intent.artProfile, `${path}.artProfile`);
  validateView(intent.view, `${path}.view`);
  const displayColorSpace = intent.displayColorSpace;
  if (typeof displayColorSpace !== 'string' || !DISPLAY_COLOR_SPACES_V2.includes(displayColorSpace as DisplayColorSpaceV2)) {
    reject(`${path}.displayColorSpace`, `必须是 ${DISPLAY_COLOR_SPACES_V2.join(' / ')} 之一`);
  }
  if (intent.outputPreview !== undefined
    && (typeof intent.outputPreview !== 'string'
      || !OUTPUT_PREVIEW_COLOR_SPACES_V2.includes(intent.outputPreview as OutputPreviewColorSpaceV2))) {
    reject(`${path}.outputPreview`, `必须是 ${OUTPUT_PREVIEW_COLOR_SPACES_V2.join(' / ')} 之一`);
  }
  if (intent.layers !== undefined) validateLayers(intent.layers, `${path}.layers`);
  if (intent.maskId !== undefined) nonEmptyString(intent.maskId, `${path}.maskId`);
  if (intent.priority !== undefined && intent.priority !== 'interactive'
    && intent.priority !== 'detail' && intent.priority !== 'background') {
    reject(`${path}.priority`, `必须是 ${RENDER_PRIORITIES_V2.join(' / ')} 之一`);
  }
  // Return the original object so adjustments (including unknown keys) are
  // neither rewritten nor stripped by validation.
  return value as RenderIntentV2;
}

export function isRenderIntentV2(value: unknown): value is RenderIntentV2 {
  try {
    parseRenderIntentV2(value);
    return true;
  } catch {
    return false;
  }
}

// Successful acceptance result of the `render.intent` JSON line RPC. It keeps
// the v1 update() return information (artProfile/lensStatus/geometry); frames
// and pixels still arrive only through render.terminal leases.
export interface RenderIntentResultV2 {
  readonly sessionId: string;
  readonly generation: number;
  readonly artProfile: string;
  readonly lensStatus?: LensProfileStatus;
  readonly geometry?: EffectiveGeometry;
}

// Optional v2 Shell bridge exposed by Electron preload as window.captrawV2.
// status describes whether the optional v2 engine/bridge was configured;
// submitIntent forwards a validated render intent to the active v2 engine.
export interface RenderV2ShellStatus {
  readonly available: boolean;
  readonly leases: number;
}
export interface CaptRAWAPIV2 {
  status(): Promise<RenderV2ShellStatus>;
  submitIntent(intent: RenderIntentV2): Promise<RenderIntentResultV2>;
  onEvent(listener: (event: RenderTerminalEventV2) => void): () => void;
  ackLease(lease: FrameLeaseV2): Promise<FrameAckResultV2 | null>;
}
declare global {
  interface Window {
    captrawV2: CaptRAWAPIV2;
  }
}

export function parseRenderIntentResultV2(value: unknown): RenderIntentResultV2 {
  const path = 'render.intent.result';
  const result = asRecord(value, path);
  onlyKeys(result, ['sessionId', 'generation', 'artProfile', 'lensStatus', 'geometry'], path);
  nonEmptyString(result.sessionId, `${path}.sessionId`);
  positiveGeneration(result.generation, `${path}.generation`);
  if (typeof result.artProfile !== 'string') reject(`${path}.artProfile`, '必须是字符串');
  if (result.lensStatus !== undefined && !isPlainRecord(result.lensStatus)) {
    reject(`${path}.lensStatus`, '必须是 JSON 对象');
  }
  if (result.geometry !== undefined && !isPlainRecord(result.geometry)) {
    reject(`${path}.geometry`, '必须是 JSON 对象');
  }
  return value as RenderIntentResultV2;
}

export function isRenderIntentResultV2(value: unknown): value is RenderIntentResultV2 {
  try {
    parseRenderIntentResultV2(value);
    return true;
  } catch {
    return false;
  }
}

export type FrameLeaseKindV2 = 'fit' | 'detail';
export type FrameLeaseRoleV2 = 'base' | 'mask' | 'luminance' | 'linear';
export const FRAME_LEASE_ROLES_V2: readonly FrameLeaseRoleV2[] = ['base', 'mask', 'luminance', 'linear'];
export type FrameEncodingV2 = 'rgba8' | 'rgba16float-le';
export type FrameColorSpaceV2 = 'srgb' | 'display-p3' | 'display-p3-linear' | 'rec709-linear';

export interface FrameFormatV2 {
  readonly bytesPerPixel: number;
  readonly colorSpaces: readonly FrameColorSpaceV2[];
}

export const FRAME_FORMATS_V2: Readonly<Record<FrameEncodingV2, FrameFormatV2>> = {
  'rgba8': { bytesPerPixel: 4, colorSpaces: ['srgb'] },
  'rgba16float-le': { bytesPerPixel: 8, colorSpaces: ['display-p3', 'display-p3-linear', 'rec709-linear'] },
};

export const FRAME_ENCODINGS_V2: readonly FrameEncodingV2[] = ['rgba8', 'rgba16float-le'];
export const FRAME_COLOR_SPACES_V2: readonly FrameColorSpaceV2[] = [
  'srgb', 'display-p3', 'display-p3-linear', 'rec709-linear',
];

export const HISTOGRAM_CHANNELS_V2 = 3;
export const HISTOGRAM_BINS_V2 = 256;

// Three channels (R, G, B) of 256 non-negative safe-integer counts.
export type HistogramV2 = readonly (readonly number[])[];

// One leased buffer. A render.terminal event carries several of these:
// exactly one `base` and at most one each of `mask`, `luminance`, `linear`.
// The lease only describes metadata; pixels stay in Core's cache file and are
// read through captraw://lease/<leaseId> (or an equivalent transport adapter).
export interface FrameLeaseV2 {
  readonly leaseId: string;
  readonly sessionId: string;
  readonly generation: number;
  readonly kind: FrameLeaseKindV2;
  readonly role: FrameLeaseRoleV2;
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
  readonly rowBytes: number;
  readonly encoding: FrameEncodingV2;
  readonly colorSpace: FrameColorSpaceV2;
  readonly maskId?: string;       // Only on role="mask".
  readonly outputProfile?: OutputPreviewColorSpaceV2; // Only on role="linear".
  readonly histogram?: HistogramV2;
}

function isFrameEncoding(value: unknown): value is FrameEncodingV2 {
  return value === 'rgba8' || value === 'rgba16float-le';
}

function isFrameColorSpace(value: unknown): value is FrameColorSpaceV2 {
  return value === 'srgb' || value === 'display-p3' || value === 'display-p3-linear' || value === 'rec709-linear';
}

function validateHistogram(value: unknown, path: string): void {
  if (!Array.isArray(value)) reject(path, '必须是 3 个通道、每通道 256 个分箱的数组');
  if (value.length !== HISTOGRAM_CHANNELS_V2) {
    reject(path, `必须恰好包含 ${HISTOGRAM_CHANNELS_V2} 个通道（实际 ${value.length}）`);
  }
  for (let channel = 0; channel < HISTOGRAM_CHANNELS_V2; channel++) {
    const bins = value[channel];
    if (!Array.isArray(bins)) reject(`${path}[${channel}]`, `必须是长度 ${HISTOGRAM_BINS_V2} 的数组`);
    if (bins.length !== HISTOGRAM_BINS_V2) {
      reject(`${path}[${channel}]`, `必须恰好包含 ${HISTOGRAM_BINS_V2} 个分箱（实际 ${bins.length}）`);
    }
    for (let bin = 0; bin < HISTOGRAM_BINS_V2; bin++) {
      const count = bins[bin];
      if (typeof count !== 'number' || !Number.isSafeInteger(count) || count < 0) {
        reject(`${path}[${channel}][${bin}]`, '必须是非负安全整数计数');
      }
    }
  }
}

function validateFrameLease(value: unknown, path: string): void {
  const lease = asRecord(value, path);
  onlyKeys(lease, [
    'leaseId', 'sessionId', 'generation', 'kind', 'role', 'x', 'y', 'width', 'height',
    'rowBytes', 'encoding', 'colorSpace', 'maskId', 'outputProfile', 'histogram',
  ], path);
  nonEmptyString(lease.leaseId, `${path}.leaseId`);
  nonEmptyString(lease.sessionId, `${path}.sessionId`);
  positiveGeneration(lease.generation, `${path}.generation`);
  if (lease.kind !== 'fit' && lease.kind !== 'detail') reject(`${path}.kind`, '必须是 fit 或 detail');
  if (lease.role !== 'base' && lease.role !== 'mask' && lease.role !== 'luminance' && lease.role !== 'linear') {
    reject(`${path}.role`, `必须是 ${FRAME_LEASE_ROLES_V2.join(' / ')} 之一`);
  }
  nonNegativeSafeInteger(lease.x, `${path}.x`);
  nonNegativeSafeInteger(lease.y, `${path}.y`);
  const width = positiveSafeInteger(lease.width, `${path}.width`);
  const height = positiveSafeInteger(lease.height, `${path}.height`);
  const encoding = lease.encoding;
  if (!isFrameEncoding(encoding)) reject(`${path}.encoding`, `必须是 ${FRAME_ENCODINGS_V2.join(' / ')} 之一`);
  const colorSpace = lease.colorSpace;
  if (!isFrameColorSpace(colorSpace)) reject(`${path}.colorSpace`, `必须是 ${FRAME_COLOR_SPACES_V2.join(' / ')} 之一`);
  const format = FRAME_FORMATS_V2[encoding];
  if (!format.colorSpaces.includes(colorSpace)) {
    reject(`${path}.colorSpace`, `encoding ${encoding} 不接受 ${colorSpace}`);
  }
  const rowBytes = positiveSafeInteger(lease.rowBytes, `${path}.rowBytes`);
  const expectedRowBytes = width * format.bytesPerPixel;
  if (!Number.isSafeInteger(expectedRowBytes)) reject(`${path}.width`, '换算的行字节数超出安全整数');
  if (rowBytes !== expectedRowBytes) {
    reject(`${path}.rowBytes`, `必须紧密排列且等于 width × 每像素字节数（期望 ${expectedRowBytes}）`);
  }
  if (!Number.isSafeInteger(rowBytes * height)) reject(`${path}.height`, '帧字节数超出安全整数');
  if (lease.maskId !== undefined) {
    if (lease.role !== 'mask') reject(`${path}.maskId`, '仅 role=mask 的 lease 允许 maskId');
    nonEmptyString(lease.maskId, `${path}.maskId`);
  }
  if (lease.outputProfile !== undefined) {
    if (lease.role !== 'linear') reject(`${path}.outputProfile`, '仅 role=linear 的 lease 允许 outputProfile');
    if (typeof lease.outputProfile !== 'string'
      || !OUTPUT_PREVIEW_COLOR_SPACES_V2.includes(lease.outputProfile as OutputPreviewColorSpaceV2)) {
      reject(`${path}.outputProfile`, `必须是 ${OUTPUT_PREVIEW_COLOR_SPACES_V2.join(' / ')} 之一`);
    }
  }
  if (lease.histogram !== undefined) validateHistogram(lease.histogram, `${path}.histogram`);
}

export function parseFrameLeaseV2(value: unknown): FrameLeaseV2 {
  validateFrameLease(value, 'frame.lease');
  return value as FrameLeaseV2;
}

export function isFrameLeaseV2(value: unknown): value is FrameLeaseV2 {
  try {
    parseFrameLeaseV2(value);
    return true;
  } catch {
    return false;
  }
}

// Shell -> Core acknowledgement. Sent only after the leased bytes have been
// consumed by every Shell consumer (copy/upload/draw completed). A duplicate,
// expired or unknown ack is a no-op and returns acknowledged:false.
export interface FrameAckV2 {
  readonly leaseId: string;
  readonly sessionId: string;
  readonly generation: number;
}

export function parseFrameAckV2(value: unknown): FrameAckV2 {
  const path = 'frame.ack';
  const ack = asRecord(value, path);
  onlyKeys(ack, ['leaseId', 'sessionId', 'generation'], path);
  nonEmptyString(ack.leaseId, `${path}.leaseId`);
  nonEmptyString(ack.sessionId, `${path}.sessionId`);
  positiveGeneration(ack.generation, `${path}.generation`);
  return value as FrameAckV2;
}

export function isFrameAckV2(value: unknown): value is FrameAckV2 {
  try {
    parseFrameAckV2(value);
    return true;
  } catch {
    return false;
  }
}

// Result of the frame.ack JSON line RPC. acknowledged:true means this ack
// released the active lease; false means it was already released/unknown.
export interface FrameAckResultV2 {
  readonly leaseId: string;
  readonly acknowledged: boolean;
}

export function parseFrameAckResultV2(value: unknown): FrameAckResultV2 {
  const path = 'frame.ack.result';
  const result = asRecord(value, path);
  onlyKeys(result, ['leaseId', 'acknowledged'], path);
  nonEmptyString(result.leaseId, `${path}.leaseId`);
  if (typeof result.acknowledged !== 'boolean') reject(`${path}.acknowledged`, '必须是布尔值');
  return value as FrameAckResultV2;
}

export function isFrameAckResultV2(value: unknown): value is FrameAckResultV2 {
  try {
    parseFrameAckResultV2(value);
    return true;
  } catch {
    return false;
  }
}

// Optional trace metrics on a terminal event: every value must be a finite
// non-negative number; metric names are open so trace fields can grow.
export type PreviewTraceV2 = Readonly<Record<string, number>>;

// Core -> Shell terminal events. Every accepted generation ends with exactly
// one of: render.terminal (success + leases), render.error (failure) or
// render.superseded (replaced by a newer accepted generation).
export interface RenderTerminalEventV2 {
  readonly event: 'render.terminal';
  readonly sessionId: string;
  readonly generation: number;
  readonly jobId: string;
  readonly kind: FrameLeaseKindV2;
  readonly fullWidth: number;
  readonly fullHeight: number;
  readonly leases: readonly FrameLeaseV2[];
  readonly elapsedMs?: number;
  readonly curveHistogram?: readonly number[] | null;
  readonly trace?: PreviewTraceV2;
}

export interface RenderErrorEventV2 {
  readonly event: 'render.error';
  readonly sessionId: string;
  readonly generation: number;
  readonly jobId: string;
  readonly kind?: FrameLeaseKindV2;
  readonly code: string;
  readonly message: string;
  readonly retryable?: boolean;
}

export interface RenderSupersededEventV2 {
  readonly event: 'render.superseded';
  readonly sessionId: string;
  readonly generation: number;
  readonly jobId: string;
  readonly kind: FrameLeaseKindV2;
  readonly supersededBy: number;
}

export type RenderEventV2 = RenderTerminalEventV2 | RenderErrorEventV2 | RenderSupersededEventV2;

function validateTrace(value: unknown, path: string): void {
  const trace = asRecord(value, path);
  for (const key of Object.keys(trace)) {
    const metric = trace[key];
    if (typeof metric !== 'number' || !Number.isFinite(metric) || metric < 0) {
      reject(`${path}.${key}`, '必须是有限非负数');
    }
  }
}

function validateCurveHistogram(value: unknown, path: string): void {
  if (value === null) return;
  if (!Array.isArray(value)) reject(path, '必须是有限非负数数组或 null');
  for (let index = 0; index < value.length; index++) {
    const sample = value[index];
    if (typeof sample !== 'number' || !Number.isFinite(sample) || sample < 0) {
      reject(`${path}[${index}]`, '必须是有限非负数');
    }
  }
}

export function parseRenderEventV2(value: unknown): RenderEventV2 {
  const root = 'render.event';
  const event = asRecord(value, root);
  if (event.event === 'render.terminal') {
    const path = 'render.terminal';
    onlyKeys(event, [
      'event', 'sessionId', 'generation', 'jobId', 'kind', 'fullWidth', 'fullHeight',
      'leases', 'elapsedMs', 'curveHistogram', 'trace',
    ], path);
    const sessionId = nonEmptyString(event.sessionId, `${path}.sessionId`);
    const generation = positiveGeneration(event.generation, `${path}.generation`);
    nonEmptyString(event.jobId, `${path}.jobId`);
    if (event.kind !== 'fit' && event.kind !== 'detail') reject(`${path}.kind`, '必须是 fit 或 detail');
    positiveSafeInteger(event.fullWidth, `${path}.fullWidth`);
    positiveSafeInteger(event.fullHeight, `${path}.fullHeight`);
    if (!Array.isArray(event.leases) || event.leases.length === 0) {
      reject(`${path}.leases`, '必须是非空的 FrameLeaseV2 数组');
    }
    let baseCount = 0;
    const seenRoles = new Set<FrameLeaseRoleV2>();
    for (let index = 0; index < event.leases.length; index++) {
      const leasePath = `${path}.leases[${index}]`;
      validateFrameLease(event.leases[index], leasePath);
      const lease = event.leases[index] as FrameLeaseV2;
      if (lease.sessionId !== sessionId) reject(`${leasePath}.sessionId`, '必须与事件 sessionId 一致');
      if (lease.generation !== generation) reject(`${leasePath}.generation`, '必须与事件 generation 一致');
      if (lease.kind !== event.kind) reject(`${leasePath}.kind`, '必须与事件 kind 一致');
      if (lease.role === 'base') {
        if (baseCount > 0) reject(`${leasePath}.role`, 'render.terminal 只能包含一个 role=base 的 lease');
        baseCount++;
      } else {
        if (seenRoles.has(lease.role)) reject(`${leasePath}.role`, `role=${lease.role} 在 render.terminal 中重复`);
        seenRoles.add(lease.role);
      }
    }
    if (baseCount !== 1) reject(`${path}.leases`, '必须恰好包含一个 role=base 的 lease');
    if (event.elapsedMs !== undefined) nonNegativeFiniteNumber(event.elapsedMs, `${path}.elapsedMs`);
    if (event.curveHistogram !== undefined) validateCurveHistogram(event.curveHistogram, `${path}.curveHistogram`);
    if (event.trace !== undefined) validateTrace(event.trace, `${path}.trace`);
    return value as RenderTerminalEventV2;
  }
  if (event.event === 'render.error') {
    const path = 'render.error';
    onlyKeys(event, ['event', 'sessionId', 'generation', 'jobId', 'kind', 'code', 'message', 'retryable'], path);
    nonEmptyString(event.sessionId, `${path}.sessionId`);
    positiveGeneration(event.generation, `${path}.generation`);
    nonEmptyString(event.jobId, `${path}.jobId`);
    if (event.kind !== undefined && event.kind !== 'fit' && event.kind !== 'detail') {
      reject(`${path}.kind`, '必须是 fit 或 detail');
    }
    nonEmptyString(event.code, `${path}.code`);
    nonEmptyString(event.message, `${path}.message`);
    if (event.retryable !== undefined && typeof event.retryable !== 'boolean') {
      reject(`${path}.retryable`, '必须是布尔值');
    }
    return value as RenderErrorEventV2;
  }
  if (event.event === 'render.superseded') {
    const path = 'render.superseded';
    onlyKeys(event, ['event', 'sessionId', 'generation', 'jobId', 'kind', 'supersededBy'], path);
    nonEmptyString(event.sessionId, `${path}.sessionId`);
    const generation = positiveGeneration(event.generation, `${path}.generation`);
    nonEmptyString(event.jobId, `${path}.jobId`);
    if (event.kind !== 'fit' && event.kind !== 'detail') reject(`${path}.kind`, '必须是 fit 或 detail');
    const supersededBy = positiveGeneration(event.supersededBy, `${path}.supersededBy`);
    if (supersededBy <= generation) reject(`${path}.supersededBy`, '必须大于被取代的 generation');
    return value as RenderSupersededEventV2;
  }
  reject(`${root}.event`, '必须是 render.terminal / render.error / render.superseded 之一');
}

export function isRenderEventV2(value: unknown): value is RenderEventV2 {
  try {
    parseRenderEventV2(value);
    return true;
  } catch {
    return false;
  }
}

function watermark(value: number | null | undefined, path: string): number | null {
  if (value === null || value === undefined) return null;
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value <= 0) {
    reject(path, '必须是已接受的正安全整数 generation，或用 null/undefined 表示尚无');
  }
  return value;
}

// Single-stream numeric helper: a candidate is stale when it is not strictly
// newer than that stream's latest accepted generation (candidate <= latest).
export function isStaleGeneration(latestAccepted: number | null | undefined, candidate: number): boolean {
  const latest = watermark(latestAccepted, 'isStaleGeneration.latestAccepted');
  const next = positiveGeneration(candidate, 'isStaleGeneration.candidate');
  return latest !== null && next <= latest;
}

// Canonical key for one (sessionId, kind) stream watermark. A Shell keeps a
// Map<string, number> or a plain JSON-object record keyed by this value; fit
// and detail are independent streams and can both publish, even when they
// carry the same generation for one edit.
export type PublishWatermarksV2 = ReadonlyMap<string, number> | Readonly<Record<string, number>>;

export interface PublishFrameV2 {
  readonly sessionId: string;
  readonly kind: FrameLeaseKindV2;
  readonly generation: number;
}

export function streamKeyV2(sessionId: string, kind: FrameLeaseKindV2): string {
  nonEmptyString(sessionId, 'streamKeyV2.sessionId');
  if (kind !== 'fit' && kind !== 'detail') reject('streamKeyV2.kind', '必须是 fit 或 detail');
  return JSON.stringify([sessionId, kind]);
}

function validateWatermarks(value: unknown): ReadonlyMap<string, number> | Readonly<Record<string, number>> {
  if (value instanceof Map) {
    for (const [key, watermarkValue] of value) {
      if (typeof key !== 'string') {
        reject('shouldPublish.watermarks', 'Map 的键必须是由 streamKeyV2(sessionId, kind) 生成的字符串');
      }
      positiveGeneration(watermarkValue, `shouldPublish.watermarks[${JSON.stringify(key)}]`);
    }
    return value as unknown as ReadonlyMap<string, number>;
  }
  if (!isPlainRecord(value)) {
    reject('shouldPublish.watermarks', '必须是 Map，或以 streamKeyV2(sessionId, kind) 为键的 JSON 对象');
  }
  for (const key of Object.keys(value)) {
    positiveGeneration(value[key], `shouldPublish.watermarks[${JSON.stringify(key)}]`);
  }
  return value as unknown as Readonly<Record<string, number>>;
}

function lookupWatermark(watermarks: ReadonlyMap<string, number> | Readonly<Record<string, number>>, key: string): number | undefined {
  if (watermarks instanceof Map) return (watermarks as ReadonlyMap<string, number>).get(key);
  const record = watermarks as Readonly<Record<string, number>>;
  return Object.hasOwn(record, key) ? record[key] : undefined;
}

// Publish only when the watermark of the frame's own (sessionId, kind) stream
// equals frame.generation. Cross-session frames, unknown/absent streams, older
// generations (behind the watermark) and generations not accepted for that
// stream all return false.
export function shouldPublish(
  watermarks: PublishWatermarksV2,
  frame: PublishFrameV2 | null | undefined,
): boolean {
  const store = validateWatermarks(watermarks);
  const candidate = asRecord(frame, 'shouldPublish.frame');
  const sessionId = nonEmptyString(candidate.sessionId, 'shouldPublish.frame.sessionId');
  if (candidate.kind !== 'fit' && candidate.kind !== 'detail') {
    reject('shouldPublish.frame.kind', '必须是 fit 或 detail');
  }
  const generation = positiveGeneration(candidate.generation, 'shouldPublish.frame.generation');
  return lookupWatermark(store, streamKeyV2(sessionId, candidate.kind)) === generation;
}

// ---------------------------------------------------------------------------
// Shell-side v2 control client
// ---------------------------------------------------------------------------
// Transport boundary: the Shell supplies one asynchronous RPC call function.
// `render.intent` and `frame.ack` params/result shapes are validated here; JSON
// line framing, id correlation, process restart and the v1/legacy channels stay
// with the Shell's transport adapter. Rejections from the transport (including
// structured Core RPC errors) propagate unchanged and never advance a local
// watermark or consume a lease hold.
export type RenderV2Transport = (
  method: 'render.intent' | 'frame.ack',
  params: RenderIntentV2 | FrameAckV2,
) => Promise<unknown>;

export interface LeaseIdentityV2 {
  readonly leaseId: string;
  readonly sessionId: string;
  readonly generation: number;
}

export type RenderEventDispositionV2 =
  | { readonly action: 'publish'; readonly event: RenderTerminalEventV2 }
  | {
      readonly action: 'discard';
      readonly event: RenderTerminalEventV2;
      readonly reason: 'unknown_stream' | 'not_current_generation' | 'duplicate';
    }
  | { readonly action: 'error'; readonly event: RenderErrorEventV2 }
  | { readonly action: 'superseded'; readonly event: RenderSupersededEventV2 }
  | {
      readonly action: 'ignore';
      readonly event: RenderErrorEventV2 | RenderSupersededEventV2;
      readonly reason: 'unknown_stream' | 'not_current_generation' | 'duplicate';
    };

interface LeaseHoldStateV2 {
  readonly ack: FrameAckV2;
  holders: number;
  released: boolean;
  ackPromise: Promise<FrameAckResultV2> | null;
}

function ackFromLease(identity: LeaseIdentityV2): FrameAckV2 {
  if (typeof identity !== 'object' || identity === null) {
    return parseFrameAckV2(identity);
  }
  const raw = identity as unknown as Record<string, unknown>;
  return parseFrameAckV2({
    leaseId: raw.leaseId,
    sessionId: raw.sessionId,
    generation: raw.generation,
  });
}

function leaseHoldKey(ack: FrameAckV2): string {
  return JSON.stringify([ack.sessionId, ack.generation, ack.leaseId]);
}

export class RenderV2Client {
  private readonly transport: RenderV2Transport;
  private readonly watermarksByStream = new Map<string, number>();
  private readonly settledByStream = new Map<string, number>();
  private readonly leaseHolds = new Map<string, LeaseHoldStateV2>();

  constructor(transport: RenderV2Transport) {
    if (typeof transport !== 'function') {
      throw new TypeError('RenderV2Client transport 必须是函数');
    }
    this.transport = transport;
  }

  // Copy of canonical streamKeyV2(sessionId, kind) -> latest accepted generation.
  watermarks(): ReadonlyMap<string, number> {
    return new Map(this.watermarksByStream);
  }

  watermark(sessionId: string, kind: FrameLeaseKindV2): number | null {
    return this.watermarksByStream.get(streamKeyV2(sessionId, kind)) ?? null;
  }

  // Picks the next strictly greater generation for one independent stream.
  nextGeneration(sessionId: string, kind: FrameLeaseKindV2): number {
    const current = this.watermark(sessionId, kind);
    if (current === null) return 1;
    if (current >= Number.MAX_SAFE_INTEGER) {
      reject('nextGeneration', '该流已达到最大安全 generation，必须重建会话');
    }
    return current + 1;
  }

  // Sends one full-snapshot intent and advances the stream watermark only when
  // a validated success result matches this request's sessionId/generation.
  // Calls are safe to overlap: a late lower-generation success never regresses
  // a higher watermark already accepted in this client.
  async submitIntent(intentInput: RenderIntentV2): Promise<RenderIntentResultV2> {
    const intent = parseRenderIntentV2(intentInput);
    const key = streamKeyV2(intent.sessionId, intent.view.kind);
    const latest = this.watermarksByStream.get(key);
    if (latest !== undefined && isStaleGeneration(latest, intent.generation)) {
      reject('render.intent.generation', '必须严格大于该流已接受的 generation');
    }
    const raw = await this.transport('render.intent', intent);
    const result = parseRenderIntentResultV2(raw);
    if (result.sessionId !== intent.sessionId) {
      reject('render.intent.result.sessionId', '必须与请求的 sessionId 一致');
    }
    if (result.generation !== intent.generation) {
      reject('render.intent.result.generation', '必须与请求的 generation 一致');
    }
    const current = this.watermarksByStream.get(key);
    if (current === undefined || result.generation > current) {
      this.watermarksByStream.set(key, result.generation);
    }
    return result;
  }

  // Classifies one Core -> Shell event against the current per-stream
  // watermark. Malformed events throw ProtocolValidationError without mutating
  // state. A 'publish' terminal is delivered once for its current generation;
  // a 'discard' terminal (unknown stream, non-current generation or duplicate)
  // must not be shown and its leases should be acknowledged (ackLease) by the
  // caller. Stale/duplicate error and superseded events are ignored; only the
  // current unsettled error/superseded clears that stream's state.
  handleEvent(raw: unknown): RenderEventDispositionV2 {
    const event = parseRenderEventV2(raw);
    if (event.event === 'render.terminal') {
      const key = streamKeyV2(event.sessionId, event.kind);
      const latest = this.watermarksByStream.get(key);
      if (latest === undefined) {
        return {action: 'discard', event, reason: 'unknown_stream'};
      }
      if (latest !== event.generation) {
        return {action: 'discard', event, reason: 'not_current_generation'};
      }
      if (this.settledByStream.get(key) === event.generation) {
        return {action: 'discard', event, reason: 'duplicate'};
      }
      this.settledByStream.set(key, event.generation);
      return {action: 'publish', event};
    }
    if (event.kind === undefined) {
      return {action: 'ignore', event, reason: 'unknown_stream'};
    }
    const key = streamKeyV2(event.sessionId, event.kind);
    const latest = this.watermarksByStream.get(key);
    if (latest === undefined) {
      return {action: 'ignore', event, reason: 'unknown_stream'};
    }
    if (latest !== event.generation) {
      return {action: 'ignore', event, reason: 'not_current_generation'};
    }
    if (this.settledByStream.get(key) === event.generation) {
      return {action: 'ignore', event, reason: 'duplicate'};
    }
    this.settledByStream.set(key, event.generation);
    if (event.event === 'render.error') {
      return {action: 'error', event};
    }
    return {action: 'superseded', event};
  }

  // Sends exactly one frame.ack for a lease identity (lease, or any object
  // carrying leaseId/sessionId/generation) and validates the acknowledged
  // result leaseId. acknowledged:false (already released/expired/unknown) is a
  // valid idempotent response, not an error.
  async ackLease(identity: LeaseIdentityV2): Promise<FrameAckResultV2> {
    const ack = ackFromLease(identity);
    return this.sendAck(ack);
  }

  // Multi-consumer lease ownership. Each consumer calls retainLease() before
  // reading/uploading/drawing and invokes the returned release exactly once
  // after its copy/upload/draw work is complete. The first N-1 releases resolve
  // null; the final release sends one frame.ack and resolves its result.
  // Retaining after the final release, or releasing twice, is rejected. A
  // transport failure rejects the final release; callers may retry ackLease
  // explicitly (or reset the client when abandoning a session).
  retainLease(identity: LeaseIdentityV2): () => Promise<FrameAckResultV2 | null> {
    const ack = ackFromLease(identity);
    const key = leaseHoldKey(ack);
    let entry = this.leaseHolds.get(key);
    if (entry === undefined) {
      entry = {ack, holders: 0, released: false, ackPromise: null};
      this.leaseHolds.set(key, entry);
    }
    if (entry.released || entry.ackPromise !== null) {
      reject('frame.ack.leaseId', `lease ${ack.leaseId} 已经释放，不能新增消费者`);
    }
    entry.holders++;
    let called = false;
    return (): Promise<FrameAckResultV2 | null> => {
      if (called) {
        return Promise.reject(new Error('frame.lease.release 已执行，不能重复释放'));
      }
      called = true;
      if (entry !== undefined && entry.holders > 0) {
        entry.holders--;
        if (entry.holders > 0) return Promise.resolve(null);
        entry.released = true;
        entry.ackPromise = this.sendAck(entry.ack);
        return entry.ackPromise;
      }
      return Promise.reject(new Error('frame.lease.release 没有对应的持有者'));
    };
  }

  // Clears local watermarks, settled generations and lease hold state. Call
  // only after in-flight work for the old engine/session has stopped.
  reset(): void {
    this.watermarksByStream.clear();
    this.settledByStream.clear();
    this.leaseHolds.clear();
  }

  private async sendAck(ack: FrameAckV2): Promise<FrameAckResultV2> {
    const raw = await this.transport('frame.ack', ack);
    const result = parseFrameAckResultV2(raw);
    if (result.leaseId !== ack.leaseId) {
      reject('frame.ack.result.leaseId', '必须与请求的 leaseId 一致');
    }
    return result;
  }
}

// ---------------------------------------------------------------------------
// Shell-side JSONL RPC peer (correlation and envelope validation)
// ---------------------------------------------------------------------------
export type RenderV2JsonlWrite = (lineWithNewline: string) => void | Promise<void>;

export type RenderV2IncomingLine =
  | { readonly kind: 'event'; readonly event: RenderEventV2 }
  | { readonly kind: 'response'; readonly id: string | number; readonly matched: boolean };

export class RenderV2RpcError extends Error {
  readonly code: string;

  constructor(code: string, message: string) {
    super(`${code}: ${message}`);
    this.name = 'RenderV2RpcError';
    this.code = code;
  }
}

interface PendingRpcCallV2 {
  readonly resolve: (value: unknown) => void;
  readonly reject: (reason: unknown) => void;
}

function responseIdKey(id: string | number): string {
  return `${typeof id}:${String(id)}`;
}

export class RenderV2JsonlRpc {
  private readonly writeLine: RenderV2JsonlWrite;
  private readonly idPrefix: string;
  private nextId = 0;
  private readonly pending = new Map<string, PendingRpcCallV2>();

  constructor(writeLine: RenderV2JsonlWrite, options?: {readonly idPrefix?: string}) {
    if (typeof writeLine !== 'function') {
      throw new TypeError('RenderV2JsonlRpc writeLine 必须是函数');
    }
    const idPrefix = options?.idPrefix ?? 'shell-v2-';
    if (typeof idPrefix !== 'string' || idPrefix.trim().length === 0) {
      reject('render.rpc.idPrefix', '必须是非空字符串');
    }
    this.writeLine = writeLine;
    this.idPrefix = idPrefix;
  }

  pendingCount(): number {
    return this.pending.size;
  }

  call(method: 'render.intent' | 'frame.ack', params: RenderIntentV2 | FrameAckV2): Promise<unknown> {
    return new Promise((resolve, reject) => {
      if (method !== 'render.intent' && method !== 'frame.ack') {
        reject(new TypeError(`RenderV2JsonlRpc 不支持方法 ${String(method)}`));
        return;
      }
      const id = `${this.idPrefix}${++this.nextId}`;
      let line: string;
      try {
        // JSON.stringify escapes all line terminators inside strings, and the
        // peer owns the single LF delimiter. Never append CR or pretty spaces.
        line = `${JSON.stringify({id, method, params})}\n`;
      } catch (error) {
        reject(error);
        return;
      }
      const key = responseIdKey(id);
      this.pending.set(key, {resolve, reject});
      let written: void | Promise<void>;
      try {
        written = this.writeLine(line);
      } catch (error) {
        this.pending.delete(key);
        reject(error);
        return;
      }
      if (written !== undefined && written !== null &&
          typeof (written as PromiseLike<void>).then === 'function') {
        Promise.resolve(written).catch((error: unknown) => {
          if (this.pending.delete(key)) reject(error);
        });
      }
    });
  }

  // Consumes exactly one JSON object line without its line terminator (as
  // returned by readline). A response with a known id settles the matching
  // pending call; unknown/stale ids return matched:false. Event lines return
  // the validated RenderEventV2 for the caller to pass to
  // RenderV2Client.handleEvent(). Malformed framing/envelopes throw
  // ProtocolValidationError; a malformed response with a pending id also
  // rejects that pending call before throwing.
  handleLine(lineInput: string): RenderV2IncomingLine {
    if (typeof lineInput !== 'string' || lineInput.length === 0) {
      reject('render.rpc.line', '必须是非空字符串');
    }
    if (lineInput.includes('\n') || lineInput.includes('\r')) {
      reject('render.rpc.line', '不能包含行终止符（readline 已剥除 LF/CRLF）');
    }
    let parsed: unknown;
    try {
      parsed = JSON.parse(lineInput);
    } catch {
      reject('render.rpc.line', '不是合法 JSON');
    }
    const record = asRecord(parsed, 'render.rpc.line');
    if (Object.hasOwn(record, 'event')) {
      if (Object.hasOwn(record, 'id')) {
        reject('render.rpc.line.id', '事件行不能包含 id');
      }
      return {kind: 'event', event: parseRenderEventV2(record)};
    }
    if (!Object.hasOwn(record, 'id')) {
      reject('render.rpc.line', '必须是事件行或带 id 的应答');
    }
    const rawId = record.id;
    const validStringId = typeof rawId === 'string' && rawId.trim().length > 0;
    const validNumberId = typeof rawId === 'number' && Number.isFinite(rawId);
    if (!validStringId && !validNumberId) {
      reject('render.rpc.id', '必须是有限数字或非空字符串');
    }
    const id = rawId as string | number;
    const key = responseIdKey(id);
    const failResponse = (reason: string): never => {
      const error = new ProtocolValidationError(`render.rpc.response：${reason}`);
      const task = this.pending.get(key);
      if (task !== undefined) {
        this.pending.delete(key);
        task.reject(error);
      }
      throw error;
    };
    for (const field of Object.keys(record)) {
      if (field !== 'id' && field !== 'result' && field !== 'error') {
        failResponse(`包含未知字段 ${field}`);
      }
    }
    const hasResult = Object.hasOwn(record, 'result');
    const hasError = Object.hasOwn(record, 'error');
    if (hasResult && hasError) {
      failResponse('不能同时包含 result 与 error');
    }
    if (!hasResult && !hasError) {
      failResponse('必须包含 result 或 error');
    }
    if (hasError) {
      let code: string;
      let message: string;
      try {
        const envelope = asRecord(record.error, 'render.rpc.error');
        onlyKeys(envelope, ['code', 'message'], 'render.rpc.error');
        code = nonEmptyString(envelope.code, 'render.rpc.error.code');
        message = nonEmptyString(envelope.message, 'render.rpc.error.message');
      } catch (error) {
        const wrapped = error instanceof ProtocolValidationError
          ? error
          : new ProtocolValidationError('render.rpc.error：应答错误信封无效');
        const task = this.pending.get(key);
        if (task !== undefined) {
          this.pending.delete(key);
          task.reject(wrapped);
        }
        throw wrapped;
      }
      const task = this.pending.get(key);
      if (task === undefined) return {kind: 'response', id, matched: false};
      this.pending.delete(key);
      task.reject(new RenderV2RpcError(code, message));
      return {kind: 'response', id, matched: true};
    }
    const task = this.pending.get(key);
    if (task === undefined) return {kind: 'response', id, matched: false};
    this.pending.delete(key);
    task.resolve(record.result);
    return {kind: 'response', id, matched: true};
  }

  // Rejects every in-flight request (engine exit, session reset, protocol
  // failure). The sequence remains monotonic so new ids never collide with
  // late responses from the old connection.
  abortPending(reason?: unknown): void {
    const error = reason instanceof Error
      ? reason
      : new Error(reason === undefined ? 'render.rpc: transport aborted' : String(reason));
    const tasks = [...this.pending.values()];
    this.pending.clear();
    for (const task of tasks) task.reject(error);
  }
}
