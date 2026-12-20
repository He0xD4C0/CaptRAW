// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Shell-side v2 engine process wrapper. Owns one child process whose stdin and
// stdout carry UTF-8 JSON Lines (LF only). It combines RenderV2JsonlRpc with
// RenderV2Client and exposes a small lifecycle/event surface for the Shell.
// The native product engine still serves v1; this class is the v2 Shell seam.
import {spawn, type ChildProcessWithoutNullStreams} from 'node:child_process';
import {EventEmitter} from 'node:events';
import {createInterface, type Interface as ReadlineInterface} from 'node:readline';
import {StringDecoder} from 'node:string_decoder';
import {
  ProtocolValidationError,
  RenderV2Client,
  RenderV2JsonlRpc,
} from '@captraw/contracts/render-v2';
import type {
  FrameAckResultV2,
  FrameLeaseKindV2,
  LeaseIdentityV2,
  RenderEventDispositionV2,
  RenderEventV2,
  RenderIntentResultV2,
  RenderIntentV2,
} from '@captraw/contracts/render-v2';

export interface RenderV2EngineOptions {
  readonly binary: string;
  readonly args?: readonly string[];
  readonly env?: Readonly<Record<string, string | undefined>>;
  readonly cwd?: string;
  readonly idPrefix?: string;
}

export interface RenderV2EngineExit {
  readonly code: number | null;
  readonly signal: string | null;
}

export interface RenderV2EngineEvent {
  readonly event: RenderEventV2;
  readonly disposition: RenderEventDispositionV2;
}

const kStderrTailChars = 64 * 1024;

export class RenderV2Engine extends EventEmitter {
  private readonly rpc: RenderV2JsonlRpc;
  private readonly client: RenderV2Client;
  private readonly child: ChildProcessWithoutNullStreams;
  private readonly reader: ReadlineInterface;
  private readonly stderrDecoder = new StringDecoder('utf8');
  private readonly exitPromise: Promise<RenderV2EngineExit>;
  private resolveExit!: (exit: RenderV2EngineExit) => void;
  private exitResolved = false;
  private exited = false;
  private stderrText = '';
  private lineChain: Promise<void> = Promise.resolve();

  constructor(options: RenderV2EngineOptions) {
    super();
    if (typeof options !== 'object' || options === null ||
        typeof options.binary !== 'string' || options.binary.trim().length === 0) {
      throw new TypeError('RenderV2Engine binary 必须是非空字符串');
    }
    if (options.args !== undefined &&
        (!Array.isArray(options.args) ||
         options.args.some((argument) => typeof argument !== 'string'))) {
      throw new TypeError('RenderV2Engine args 必须是字符串数组');
    }
    if (options.cwd !== undefined && typeof options.cwd !== 'string') {
      throw new TypeError('RenderV2Engine cwd 必须是字符串');
    }
    this.exitPromise = new Promise((resolve) => { this.resolveExit = resolve; });

    // Construct the peer before spawning so invalid idPrefix fails without a
    // leaked child process. The writer is called only after spawn below.
    this.rpc = new RenderV2JsonlRpc((line) => {
      if (this.exited || this.child.stdin.destroyed ||
          this.child.stdin.writableEnded) {
        return Promise.reject(new Error('render v2 engine is not running'));
      }
      return new Promise<void>((resolve, reject) => {
        this.child.stdin.write(line, (error) => {
          if (error) reject(error);
          else resolve();
        });
      });
    }, options.idPrefix === undefined ? undefined : {idPrefix: options.idPrefix});
    this.client = new RenderV2Client((method, params) => this.rpc.call(method, params));

    const args = options.args === undefined ? [] : [...options.args];
    const environment = options.env === undefined
      ? process.env
      : {...process.env, ...options.env};
    this.child = spawn(options.binary, args, {
      stdio: 'pipe',
      windowsHide: true,
      env: environment,
      ...(options.cwd === undefined ? {} : {cwd: options.cwd}),
    });

    this.reader = createInterface({input: this.child.stdout});
    this.reader.on('line', (line) => {
      // readline may emit a response line and the terminal event it enabled
      // in the same tick. Serializing lines through a promise chain lets the
      // submitIntent continuation advance the stream watermark before the
      // following event is classified (protocol order: response then event).
      this.lineChain = this.lineChain
        .then(() => { this.processLine(line); })
        .catch((error: unknown) => {
          this.emit('protocol-error', error);
        });
    });
    this.reader.on('error', (error) => {
      this.emit('protocol-error', new Error(`render v2 stdout failed: ${error.message}`));
    });
    this.child.stdin.on('error', (error) => {
      // Write callbacks generally surface the same error to pending calls; this
      // listener prevents an unhandled stream 'error' from crashing the Shell.
      this.emit('transport-error', error);
    });
    this.child.stderr.on('data', (chunk: Buffer | string) => {
      const text = typeof chunk === 'string' ? chunk : this.stderrDecoder.write(chunk);
      this.stderrText = (this.stderrText + text).slice(-kStderrTailChars);
    });
    this.child.once('error', (error) => {
      this.emit('engine-error', error);
      this.finishExit(null, null, error);
    });
    this.child.once('exit', (code, signal) => {
      this.finishExit(code, signal === null ? null : String(signal));
    });
  }

  get alive(): boolean {
    return !this.exited && this.child.exitCode === null &&
           this.child.signalCode === null;
  }

  // Returns the last at most 64 KiB of UTF-8 stderr captured from the child.
  stderrTail(): string {
    return this.stderrText;
  }

  pendingCount(): number {
    return this.rpc.pendingCount();
  }

  submitIntent(intent: RenderIntentV2): Promise<RenderIntentResultV2> {
    return this.client.submitIntent(intent);
  }

  ackLease(identity: LeaseIdentityV2): Promise<FrameAckResultV2> {
    return this.client.ackLease(identity);
  }

  retainLease(identity: LeaseIdentityV2): () => Promise<FrameAckResultV2 | null> {
    return this.client.retainLease(identity);
  }

  watermark(sessionId: string, kind: FrameLeaseKindV2): number | null {
    return this.client.watermark(sessionId, kind);
  }

  watermarks(): ReadonlyMap<string, number> {
    return this.client.watermarks();
  }

  nextGeneration(sessionId: string, kind: FrameLeaseKindV2): number {
    return this.client.nextGeneration(sessionId, kind);
  }

  // Clears Shell-side watermarks, dedupe and lease holds. Callers must stop
  // in-flight consumers first; transport-level pending calls are unaffected.
  reset(): void {
    this.client.reset();
  }

  // Ends stdin and waits for the child to exit normally (or via its own error).
  close(): Promise<RenderV2EngineExit> {
    this.endInput();
    return this.exitPromise;
  }

  // Ends stdin and sends SIGTERM, then waits for the exit record.
  terminate(): Promise<RenderV2EngineExit> {
    this.endInput();
    if (!this.exited) this.child.kill();
    return this.exitPromise;
  }

  private endInput(): void {
    if (!this.child.stdin.destroyed && !this.child.stdin.writableEnded) {
      try {
        this.child.stdin.end();
      } catch {
        // The exit handler still resolves the lifecycle promise.
      }
    }
  }

  private finishExit(code: number | null, signal: string | null, reason?: unknown):
      void {
    if (this.exitResolved) return;
    this.exitResolved = true;
    this.exited = true;
    const tail = this.stderrDecoder.end();
    if (tail.length > 0) {
      this.stderrText = (this.stderrText + tail).slice(-kStderrTailChars);
    }
    this.reader.close();
    const error = reason instanceof Error
      ? reason
      : new Error(`render v2 engine exited (${code === null ? 'unknown' : code}${signal ? `, ${signal}` : ''})`);
    this.rpc.abortPending(error);
    this.emit('engine-exit', {code, signal});
    this.resolveExit({code, signal});
  }

  private processLine(line: string): void {
    if (this.exited) return;
    let incoming;
    try {
      incoming = this.rpc.handleLine(line);
    } catch (error) {
      this.emit('protocol-error', error);
      return;
    }
    if (incoming.kind !== 'event') return;
    let disposition;
    try {
      disposition = this.client.handleEvent(incoming.event);
    } catch (error) {
      this.emit('protocol-error', error);
      return;
    }
    this.emit('render-event', {event: incoming.event, disposition});
  }
}
