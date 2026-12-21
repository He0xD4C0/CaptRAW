// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Shell-side v2 lease byte reader and consumer coordinator. The transport maps
// one leaseId to an owned ArrayBuffer/Uint8Array (for example the Shell's
// captraw://lease/<id> handler); this module validates the metadata-derived
// byte length, maps read errors and keeps a lease retained until every
// consumer's async work has finished before sending the single frame.ack.
import {
  parseFrameLeaseV2,
  ProtocolValidationError,
} from '@captraw/contracts/render-v2';
import type {
  FrameAckResultV2,
  FrameLeaseV2,
  LeaseIdentityV2,
} from '@captraw/contracts/render-v2';

export const RENDER_V2_LEASE_ERROR_CODES = [
  'lease_expired',
  'lease_not_found',
  'lease_io_error',
] as const;

export type RenderV2LeaseErrorCode =
  typeof RENDER_V2_LEASE_ERROR_CODES[number];

export class RenderV2LeaseReadError extends Error {
  readonly code: RenderV2LeaseErrorCode;
  readonly originalError: unknown;

  constructor(code: RenderV2LeaseErrorCode, message: string, originalError?: unknown) {
    super(message);
    this.name = 'RenderV2LeaseReadError';
    this.code = code;
    this.originalError = originalError;
  }
}

export type RenderV2LeaseReadResult = ArrayBuffer | Uint8Array;
export type RenderV2LeaseRead = (
  leaseId: string,
) => RenderV2LeaseReadResult | Promise<RenderV2LeaseReadResult>;

export interface RenderV2LeaseAckSource {
  retainLease(identity: LeaseIdentityV2):
    () => Promise<FrameAckResultV2 | null>;
}

function isLeaseErrorCode(value: unknown): value is RenderV2LeaseErrorCode {
  return typeof value === 'string' &&
    (RENDER_V2_LEASE_ERROR_CODES as readonly string[]).includes(value);
}

export function isRenderV2LeaseErrorCode(
  value: unknown,
): value is RenderV2LeaseErrorCode {
  return isLeaseErrorCode(value);
}

function leaseErrorCode(error: unknown): RenderV2LeaseErrorCode | null {
  if (typeof error !== 'object' || error === null || !('code' in error)) {
    return null;
  }
  const code = (error as {code?: unknown}).code;
  return isLeaseErrorCode(code) ? code : null;
}

function errorMessage(error: unknown): string {
  if (error instanceof Error) return error.message;
  if (typeof error === 'object' && error !== null && 'message' in error) {
    const message = (error as {message?: unknown}).message;
    if (typeof message === 'string') return message;
  }
  return String(error);
}

// Exact tight byte length implied by a validated FrameLeaseV2. parseFrameLeaseV2
// already proves rowBytes == width * bytesPerPixel and that rowBytes * height
// is a safe integer.
export function expectedLeaseByteLengthV2(lease: FrameLeaseV2): number {
  const parsed = parseFrameLeaseV2(lease);
  return parsed.rowBytes * parsed.height;
}

// Reads one lease through the Shell transport. Metadata errors throw
// ProtocolValidationError before the transport is called. Transport failures
// carrying lease_expired/lease_not_found/lease_io_error keep their code;
// unknown failures, invalid return values and byte-length mismatches become
// lease_io_error. The returned Uint8Array is the transport's view (not copied);
// consumers needing to retain bytes beyond their useLease callback must copy
// them themselves or keep their own lease hold.
export async function readLeaseBytesV2(
  lease: FrameLeaseV2,
  read: RenderV2LeaseRead,
): Promise<Uint8Array> {
  if (typeof read !== 'function') {
    throw new TypeError('RenderV2LeaseRead 必须是函数');
  }
  const parsed = parseFrameLeaseV2(lease);
  const expected = parsed.rowBytes * parsed.height;
  let raw: unknown;
  try {
    raw = await read(parsed.leaseId);
  } catch (error) {
    if (error instanceof RenderV2LeaseReadError) throw error;
    const code = leaseErrorCode(error) ?? 'lease_io_error';
    throw new RenderV2LeaseReadError(
      code, `lease ${parsed.leaseId}: ${errorMessage(error)}`, error);
  }
  let bytes: Uint8Array;
  if (raw instanceof ArrayBuffer) {
    bytes = new Uint8Array(raw);
  } else if (raw instanceof Uint8Array) {
    bytes = raw;
  } else {
    throw new RenderV2LeaseReadError(
      'lease_io_error',
      `lease ${parsed.leaseId}: 传输必须返回 ArrayBuffer 或 Uint8Array`,
      raw);
  }
  if (bytes.byteLength !== expected) {
    throw new RenderV2LeaseReadError(
      'lease_io_error',
      `lease ${parsed.leaseId}: 字节长度 ${bytes.byteLength} 与期望 ${expected} 不一致`);
  }
  return bytes;
}

// Coordinates one consumer of a published lease. Every consumer calls
// useLease(); the client's retain/release reference count means the single
// frame.ack is sent only after all consumers finish (including failures).
// A read/consume failure still releases this consumer's hold and propagates
// the primary error; if both the consumer work and ack fail, the primary error
// wins. Consumers must not start after the final release has begun.
export class RenderV2LeaseConsumer {
  private readonly ackSource: RenderV2LeaseAckSource;
  private readonly read: RenderV2LeaseRead;

  constructor(ackSource: RenderV2LeaseAckSource, read: RenderV2LeaseRead) {
    if (typeof ackSource !== 'object' || ackSource === null ||
        typeof ackSource.retainLease !== 'function') {
      throw new TypeError('RenderV2LeaseConsumer ackSource 必须提供 retainLease()');
    }
    if (typeof read !== 'function') {
      throw new TypeError('RenderV2LeaseConsumer read 必须是函数');
    }
    this.ackSource = ackSource;
    this.read = read;
  }

  async useLease<T>(
    lease: FrameLeaseV2,
    consume: (bytes: Uint8Array, lease: FrameLeaseV2) => T | Promise<T>,
  ): Promise<T> {
    const parsed = parseFrameLeaseV2(lease);
    if (typeof consume !== 'function') {
      throw new TypeError('RenderV2LeaseConsumer consume 必须是函数');
    }
    const release = this.retainLease(parsed);
    let result: T | undefined;
    let primaryFailed = false;
    let primaryError: unknown;
    try {
      const bytes = await readLeaseBytesV2(parsed, this.read);
      result = await consume(bytes, parsed);
    } catch (error) {
      primaryFailed = true;
      primaryError = error;
    }
    let releaseFailed = false;
    let releaseError: unknown;
    try {
      await release();
    } catch (error) {
      releaseFailed = true;
      releaseError = error;
    }
    if (primaryFailed) throw primaryError;
    if (releaseFailed) throw releaseError;
    return result as T;
  }

  // Acquires one independent consumer hold. The returned function is
  // idempotent and performs the final ack after this hold (and all others)
  // release. Callers that only need a one-shot acknowledgement can invoke it
  // immediately; a transport failure is propagated and can be retried only by
  // acquiring a fresh hold.
  retainLease(lease: FrameLeaseV2): () => Promise<FrameAckResultV2 | null> {
    const parsed = parseFrameLeaseV2(lease);
    const release = this.ackSource.retainLease(parsed);
    let begun = false;
    let pending: Promise<FrameAckResultV2 | null> | null = null;
    return () => {
      if (begun) return pending ?? Promise.resolve(null);
      begun = true;
      pending = Promise.resolve().then(() => release());
      return pending;
    };
  }
}

// ---------------------------------------------------------------------------
// captraw://lease/<encoded-leaseId> protocol and fetch adapter
// ---------------------------------------------------------------------------
const kLeaseProtocolHost = 'lease';

// Builds the canonical custom-scheme URL. The leaseId is one percent-encoded
// path segment; the dot IDs "." and ".." cannot be represented safely by the
// URL standard, so they are rejected here.
export function leaseProtocolUrlV2(leaseId: string): string {
  if (typeof leaseId !== 'string' || leaseId.trim().length === 0) {
    throw new TypeError('leaseId 必须是非空字符串');
  }
  if (leaseId === '.' || leaseId === '..') {
    throw new TypeError('leaseId "." / ".." 不能安全编码为 URL 路径段');
  }
  return `captraw://${kLeaseProtocolHost}/${encodeURIComponent(leaseId)}`;
}

// Parses exactly captraw://lease/<one encoded segment> with no credentials,
// port, query, fragment or extra path slash. Returns null for any other URL.
export function parseLeaseProtocolUrlV2(url: string): string | null {
  if (typeof url !== 'string' || url.length === 0) return null;
  let parsed: URL;
  try {
    parsed = new URL(url);
  } catch {
    return null;
  }
  if (parsed.protocol !== 'captraw:' ||
      parsed.hostname !== kLeaseProtocolHost ||
      parsed.username !== '' || parsed.password !== '' ||
      parsed.port !== '' || parsed.search !== '' || parsed.hash !== '') {
    return null;
  }
  if (!parsed.pathname.startsWith('/') || parsed.pathname.length <= 1 ||
      parsed.pathname.indexOf('/', 1) !== -1) {
    return null;
  }
  let leaseId: string;
  try {
    leaseId = decodeURIComponent(parsed.pathname.slice(1));
  } catch {
    return null;
  }
  if (leaseId.length === 0 || leaseId === '.' || leaseId === '..') return null;
  return leaseId;
}

const kLeaseErrorStatus: Readonly<Record<RenderV2LeaseErrorCode, number>> = {
  lease_expired: 410,
  lease_not_found: 404,
  lease_io_error: 502,
};

export interface RenderV2LeaseProtocolRequestLike {
  readonly url: string;
  readonly method?: string;
}

function protocolErrorResponse(
  status: number, code: string, message: string,
  leaseErrorCode?: RenderV2LeaseErrorCode,
): Response {
  const headers = new Headers({
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'access-control-allow-origin': '*',
  });
  if (leaseErrorCode !== undefined) {
    headers.set('x-captraw-lease-error', leaseErrorCode);
  }
  return new Response(JSON.stringify({error: {code, message}}), {status, headers});
}

// Registry-backed request handler for a Shell custom protocol. Register each
// published lease's metadata before exposing its URL; callers fetch the URL
// with fetch(), read the ArrayBuffer and acknowledge through the protocol's
// existing frame.ack path. The handler returns 200 octet-stream bytes or JSON
// failure Responses (404/410/502 for lease errors with x-captraw-lease-error,
// plus 400 invalid URL and 405 non-GET). It does not acknowledge or delete
// anything itself, and it never opens filesystem paths supplied by the URL.
export class RenderV2LeaseProtocol {
  private readonly read: RenderV2LeaseRead;
  private readonly leases = new Map<string, FrameLeaseV2>();

  constructor(read: RenderV2LeaseRead) {
    if (typeof read !== 'function') {
      throw new TypeError('RenderV2LeaseProtocol read 必须是函数');
    }
    this.read = read;
  }

  registerLease(lease: FrameLeaseV2): FrameLeaseV2 {
    const parsed = parseFrameLeaseV2(lease);
    if (this.leases.has(parsed.leaseId)) {
      throw new ProtocolValidationError(
        `render.lease.leaseId：租约 ${parsed.leaseId} 已注册`);
    }
    this.leases.set(parsed.leaseId, parsed);
    return parsed;
  }

  unregisterLease(leaseId: string): boolean {
    return this.leases.delete(leaseId);
  }

  hasLease(leaseId: string): boolean {
    return this.leases.has(leaseId);
  }

  registeredCount(): number {
    return this.leases.size;
  }

  clear(): void {
    this.leases.clear();
  }

  async handle(
    request: RenderV2LeaseProtocolRequestLike | string,
  ): Promise<Response> {
    let url: string | undefined;
    let method = 'GET';
    if (typeof request === 'string') {
      url = request;
    } else if (typeof request === 'object' && request !== null) {
      url = request.url;
      if (typeof request.method === 'string') method = request.method.toUpperCase();
    }
    if (typeof url !== 'string') {
      return protocolErrorResponse(400, 'invalid_lease_url', '租约请求缺少 URL');
    }
    const leaseId = parseLeaseProtocolUrlV2(url);
    if (leaseId === null) {
      return protocolErrorResponse(400, 'invalid_lease_url',
        '仅支持 captraw://lease/<leaseId>');
    }
    if (method !== 'GET') {
      return protocolErrorResponse(405, 'method_not_allowed',
        '租约协议只接受 GET');
    }
    const lease = this.leases.get(leaseId);
    if (lease === undefined) {
      return protocolErrorResponse(404, 'lease_not_found',
        `lease ${leaseId}: 未注册或已释放`, 'lease_not_found');
    }
    let bytes: Uint8Array;
    try {
      bytes = await readLeaseBytesV2(lease, this.read);
    } catch (error) {
      if (error instanceof RenderV2LeaseReadError) {
        return protocolErrorResponse(
          kLeaseErrorStatus[error.code], error.code, error.message, error.code);
      }
      return protocolErrorResponse(502, 'lease_io_error',
        `lease ${leaseId}: 租约读取失败`, 'lease_io_error');
    }
    return new Response(bytes, {
      status: 200,
      headers: {
        'content-type': 'application/octet-stream',
        'cache-control': 'no-store',
        'content-length': String(bytes.byteLength),
        'access-control-allow-origin': '*',
      },
    });
  }
}

export type RenderV2FetchLike = (
  url: string,
  init?: {method?: string},
) => Promise<Response>;

const kStatusLeaseError = (status: number): RenderV2LeaseErrorCode =>
  status === 404 ? 'lease_not_found' :
  status === 410 ? 'lease_expired' : 'lease_io_error';

// Adapts fetch('captraw://lease/<encoded-id>') to the lease byte-reader seam.
// Successful responses must expose arrayBuffer(); failure responses use the
// x-captraw-lease-error header (when it carries a valid contract code) or the
// HTTP status (404/410/other->lease_io_error), with JSON {error:{message}}
// used for diagnostics when present. Fetch/network failures are left for
// readLeaseBytesV2 to wrap as lease_io_error.
export function createFetchLeaseReadV2(
  fetchImpl: RenderV2FetchLike = (url, init) => globalThis.fetch(url, init),
): RenderV2LeaseRead {
  return async (leaseId: string): Promise<Uint8Array> => {
    const response = await fetchImpl(leaseProtocolUrlV2(leaseId));
    if (!response.ok) {
      const headerCode = response.headers.get('x-captraw-lease-error');
      const code = isLeaseErrorCode(headerCode)
        ? headerCode
        : kStatusLeaseError(response.status);
      let message = `lease ${leaseId}: HTTP ${response.status}`;
      try {
        const body = await response.json() as {error?: {message?: unknown}};
        if (typeof body?.error?.message === 'string' &&
            body.error.message.length > 0) {
          message = body.error.message;
        }
      } catch {
        // Non-JSON failure bodies keep the status-based diagnostic.
      }
      throw new RenderV2LeaseReadError(code, message);
    }
    return new Uint8Array(await response.arrayBuffer());
  };
}
