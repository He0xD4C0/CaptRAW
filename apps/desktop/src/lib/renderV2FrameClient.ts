// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Renderer-side consumer for opt-in v2 terminal frames. It receives published
// terminals pushed by Electron main, fetches each captraw://lease/<id> bytes,
// verifies the contract-derived byte length, and exposes one-shot release.
import type {
  CaptRAWAPIV2,
  FrameLeaseV2,
  RenderIntentResultV2,
  RenderIntentV2,
  RenderTerminalEventV2,
} from '@captraw/contracts/render-v2';

export interface RenderV2FrameBundle {
  readonly terminal: RenderTerminalEventV2;
  readonly result: RenderIntentResultV2;
  readonly leases: readonly {readonly lease: FrameLeaseV2; readonly bytes: Uint8Array}[];
}

export type RenderV2RendererFetch = (url: string) => Promise<Response>;

interface PendingTerminal {
  readonly key: string;
  readonly resolve: (event: RenderTerminalEventV2) => void;
  readonly reject: (error: Error) => void;
  readonly timer: ReturnType<typeof setTimeout>;
}

function terminalKey(sessionId: string, generation: number, kind: string): string {
  return `${sessionId}\u0000${generation}\u0000${kind}`;
}

export class RenderV2FrameClient {
  private readonly api: CaptRAWAPIV2;
  private readonly fetchFrame: RenderV2RendererFetch;
  private readonly timeoutMs: number;
  private readonly unsubscribe: () => void;
  private readonly pending = new Map<string, PendingTerminal>();
  private readonly acknowledged = new WeakSet<RenderV2FrameBundle>();
  private disposed = false;

  constructor(api: CaptRAWAPIV2, fetchFrame: RenderV2RendererFetch = url => globalThis.fetch(url),
              timeoutMs = 15000) {
    if (typeof api !== 'object' || api === null ||
        typeof api.status !== 'function' || typeof api.submitIntent !== 'function' ||
        typeof api.onEvent !== 'function' || typeof api.ackLease !== 'function' ||
        typeof fetchFrame !== 'function' || !Number.isFinite(timeoutMs) || timeoutMs <= 0) {
      throw new TypeError('RenderV2FrameClient options are invalid');
    }
    this.api = api;
    this.fetchFrame = fetchFrame;
    this.timeoutMs = timeoutMs;
    this.unsubscribe = api.onEvent(event => {
      if (this.disposed || event.event !== 'render.terminal') return;
      const key = terminalKey(event.sessionId, event.generation, event.kind);
      const pending = this.pending.get(key);
      if (pending !== undefined) {
        this.pending.delete(key);
        clearTimeout(pending.timer);
        pending.resolve(event);
      }
    });
  }

  async request(intent: RenderIntentV2): Promise<RenderV2FrameBundle> {
    if (this.disposed) throw new Error('RenderV2FrameClient is disposed');
    const state = await this.api.status();
    if (this.disposed) throw new Error('RenderV2FrameClient is disposed');
    if (!state.available) throw new Error('Render v2 backend is not configured');
    const key = terminalKey(intent.sessionId, intent.generation, intent.view.kind);
    if (this.pending.has(key)) throw new Error(`Render v2 request already pending: ${key}`);
    const terminalPromise = new Promise<RenderTerminalEventV2>((resolve, reject) => {
      const timer = setTimeout(() => {
        if (this.pending.delete(key)) reject(new Error('Render v2 terminal timeout'));
      }, this.timeoutMs);
      this.pending.set(key, {key, resolve, reject, timer});
    });
    let result: RenderIntentResultV2;
    try {
      result = await this.api.submitIntent(intent);
    } catch (error) {
      const pending = this.pending.get(key);
      if (pending !== undefined) {
        this.pending.delete(key);
        clearTimeout(pending.timer);
      }
      throw error;
    }
    const terminal = await terminalPromise;
    const frames: {lease: FrameLeaseV2; bytes: Uint8Array}[] = [];
    try {
      for (const lease of terminal.leases) {
        const bytes = await this.readLease(lease);
        if (this.disposed) throw new Error('RenderV2FrameClient is disposed');
        frames.push({lease, bytes});
      }
    } catch (error) {
      await this.acknowledgeLeases(terminal.leases).catch(() => {});
      throw error;
    }
    return {terminal, result, leases: frames};
  }

  async acknowledge(bundle: RenderV2FrameBundle): Promise<void> {
    if (this.acknowledged.has(bundle)) return;
    await this.acknowledgeLeases(bundle.terminal.leases);
    this.acknowledged.add(bundle);
  }

  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    this.unsubscribe();
    for (const pending of this.pending.values()) {
      clearTimeout(pending.timer);
      pending.reject(new Error('RenderV2FrameClient disposed'));
    }
    this.pending.clear();
  }

  private async readLease(lease: FrameLeaseV2): Promise<Uint8Array> {
    if (lease.leaseId === '.' || lease.leaseId === '..') {
      throw new Error(`unsafe lease id: ${lease.leaseId}`);
    }
    const url = `captraw://lease/${encodeURIComponent(lease.leaseId)}`;
    const response = await this.fetchFrame(url);
    if (!response.ok) {
      const errorCode = response.headers.get('x-captraw-lease-error') ?? 'io_error';
      let message = `lease ${lease.leaseId}: HTTP ${response.status}`;
      try {
        const body = await response.json() as {error?: {message?: unknown}};
        if (typeof body?.error?.message === 'string') message = body.error.message;
      } catch {}
      throw new Error(`${errorCode}: ${message}`);
    }
    const bytes = new Uint8Array(await response.arrayBuffer());
    const expected = lease.rowBytes * lease.height;
    if (bytes.byteLength !== expected) {
      throw new Error(`lease ${lease.leaseId}: length ${bytes.byteLength}, expected ${expected}`);
    }
    return bytes;
  }

  private async acknowledgeLeases(leases: readonly FrameLeaseV2[]): Promise<void> {
    const errors: unknown[] = [];
    for (const lease of leases) {
      try { await this.api.ackLease(lease); }
      catch (error) { errors.push(error); }
    }
    if (errors.length > 0) {
      throw new AggregateError(errors, 'one or more v2 lease acknowledgements failed');
    }
  }
}
