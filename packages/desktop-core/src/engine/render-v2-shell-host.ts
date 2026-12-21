// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Shell-side composition of the v2 engine process and custom-protocol lease
// transport. Publishing a terminal registers its leases before notifying the
// Shell; consumers read bytes through RenderV2LeaseConsumer and the final
// retain/release ack unregisters the protocol entry. Discarded terminals only
// auto-ack leases that are not currently registered (a duplicate terminal for
// an already published, unconsumed lease must not release it early).
import {
  createFetchLeaseReadV2,
  RenderV2LeaseConsumer,
  RenderV2LeaseProtocol,
} from './render-v2-lease.js';
import type {
  RenderV2LeaseAckSource,
  RenderV2LeaseProtocolRequestLike,
  RenderV2LeaseRead,
} from './render-v2-lease.js';
import type {
  RenderV2Engine,
  RenderV2EngineEvent,
  RenderV2EngineExit,
} from './render-v2-engine.js';
import type {
  FrameAckResultV2,
  FrameLeaseV2,
  LeaseIdentityV2,
  RenderIntentResultV2,
  RenderIntentV2,
  RenderTerminalEventV2,
} from '@captraw/contracts/render-v2';

export interface RenderV2ShellHostOptions {
  readonly engine: RenderV2Engine;
  readonly readLease: RenderV2LeaseRead;
  readonly onPublished?: (event: RenderTerminalEventV2) => void | Promise<void>;
  readonly onError?: (error: unknown) => void;
}

export class RenderV2ShellHost {
  private readonly engine: RenderV2Engine;
  private readonly protocol: RenderV2LeaseProtocol;
  private readonly consumer: RenderV2LeaseConsumer;
  private readonly onPublished?: RenderV2ShellHostOptions['onPublished'];
  private readonly onError?: RenderV2ShellHostOptions['onError'];
  private readonly renderListener: (value: RenderV2EngineEvent) => void;
  private readonly protocolListener: (error: unknown) => void;
  private readonly transportListener: (error: unknown) => void;
  private readonly exitListener: (exit: RenderV2EngineExit) => void;
  private disposed = false;

  constructor(options: RenderV2ShellHostOptions) {
    if (typeof options !== 'object' || options === null ||
        typeof options.engine !== 'object' || options.engine === null ||
        typeof options.readLease !== 'function' ||
        (options.onPublished !== undefined &&
         typeof options.onPublished !== 'function') ||
        (options.onError !== undefined && typeof options.onError !== 'function')) {
      throw new TypeError('RenderV2ShellHost options are invalid');
    }
    this.engine = options.engine;
    this.onPublished = options.onPublished;
    this.onError = options.onError;
    this.protocol = new RenderV2LeaseProtocol(options.readLease);
    const ackSource: RenderV2LeaseAckSource = {
      retainLease: (identity: LeaseIdentityV2) => {
        const release = this.engine.retainLease(identity);
        return async (): Promise<FrameAckResultV2 | null> => {
          const result = await release();
          if (result !== null) {
            this.protocol.unregisterLease(identity.leaseId);
          }
          return result;
        };
      },
    };
    const protocolRead = createFetchLeaseReadV2(
      (url, init) => this.protocol.handle(init === undefined ? url : {url, ...init}));
    this.consumer = new RenderV2LeaseConsumer(ackSource, protocolRead);
    this.renderListener = value => { this.handleRenderEvent(value); };
    this.protocolListener = error => { this.report(error); };
    this.transportListener = error => { this.report(error); };
    this.exitListener = () => { this.protocol.clear(); };
    this.engine.on('render-event', this.renderListener);
    this.engine.on('protocol-error', this.protocolListener);
    this.engine.on('engine-error', this.protocolListener);
    this.engine.on('transport-error', this.transportListener);
    this.engine.on('engine-exit', this.exitListener);
  }

  get closed(): boolean {
    return this.disposed;
  }

  registeredCount(): number {
    return this.protocol.registeredCount();
  }

  hasLease(leaseId: string): boolean {
    return this.protocol.hasLease(leaseId);
  }

  handle(request: RenderV2LeaseProtocolRequestLike | string): Promise<Response> {
    if (this.disposed) {
      return Promise.resolve(new Response(
        JSON.stringify({error: {code: 'host_closed', message: 'render v2 shell host is closed'}}),
        {status: 503, headers: {'content-type': 'application/json; charset=utf-8'}}));
    }
    return this.protocol.handle(request);
  }

  submitIntent(intent: RenderIntentV2): Promise<RenderIntentResultV2> {
    if (this.disposed) {
      return Promise.reject(new Error('render v2 shell host is closed'));
    }
    return this.engine.submitIntent(intent);
  }

  useLease<T>(
    lease: FrameLeaseV2,
    consume: (bytes: Uint8Array, lease: FrameLeaseV2) => T | Promise<T>,
  ): Promise<T> {
    return this.consumer.useLease(lease, consume);
  }

  // One-shot acknowledgement for a renderer that fetched lease bytes itself
  // over captraw://lease. The final engine frame.ack result is returned and a
  // successful final acknowledgement unregisters the protocol entry.
  async ackLease(lease: FrameLeaseV2): Promise<FrameAckResultV2 | null> {
    if (this.disposed) {
      throw new Error('render v2 shell host is closed');
    }
    return this.consumer.retainLease(lease)();
  }

  // Removes protocol registrations and listeners without terminating the
  // engine (useful when replacing only the Shell transport).
  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    this.engine.off('render-event', this.renderListener);
    this.engine.off('protocol-error', this.protocolListener);
    this.engine.off('engine-error', this.protocolListener);
    this.engine.off('transport-error', this.transportListener);
    this.engine.off('engine-exit', this.exitListener);
    this.protocol.clear();
  }

  async close(): Promise<RenderV2EngineExit> {
    this.dispose();
    return this.engine.terminate();
  }

  private report(error: unknown): void {
    if (this.onError) this.onError(error);
  }

  private handleRenderEvent(value: RenderV2EngineEvent): void {
    if (this.disposed || value.event.event !== 'render.terminal') return;
    const event = value.event;
    if (value.disposition.action === 'discard') {
      for (const lease of event.leases) {
        if (this.protocol.hasLease(lease.leaseId)) continue;
        void this.engine.ackLease(lease).catch(error => { this.report(error); });
      }
      return;
    }
    if (value.disposition.action !== 'publish') return;
    const added: string[] = [];
    try {
      for (const lease of event.leases) {
        if (this.protocol.hasLease(lease.leaseId)) {
          throw new Error(`lease ${lease.leaseId} is already registered`);
        }
        this.protocol.registerLease(lease);
        added.push(lease.leaseId);
      }
    } catch (error) {
      for (const leaseId of added) this.protocol.unregisterLease(leaseId);
      this.report(error);
      return;
    }
    if (this.onPublished) {
      try {
        Promise.resolve(this.onPublished(event)).catch(error => { this.report(error); });
      } catch (error) {
        this.report(error);
      }
    }
  }
}
