// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Electron-main composition for the optional v2 engine. The product still
// defaults to v1; a v2 bridge is created only when explicitly configured.
import {lstat, readFile, realpath} from 'node:fs/promises';
import {isAbsolute, relative, resolve} from 'node:path';
import {
  RenderV2Engine,
  RenderV2LeaseReadError,
  RenderV2ShellHost,
} from '@captraw/desktop-core/engine';
import type {
  RenderV2EngineExit,
  RenderV2LeaseRead,
} from '@captraw/desktop-core/engine';
import type {RenderTerminalEventV2} from '@captraw/contracts/render-v2';

export interface RenderV2BridgeOptions {
  readonly binary: string;
  readonly args?: readonly string[];
  readonly leaseDir: string;
  readonly env?: Readonly<Record<string, string | undefined>>;
  readonly cwd?: string;
  readonly onPublished?: (event: RenderTerminalEventV2) => void | Promise<void>;
  readonly onError?: (error: unknown) => void;
}

export interface RenderV2Bridge {
  readonly engine: RenderV2Engine;
  readonly host: RenderV2ShellHost;
  readonly leaseDir: string;
  close(): Promise<RenderV2EngineExit>;
}

function leaseFileName(leaseId: string): string | null {
  if (typeof leaseId !== 'string' || leaseId.length === 0 ||
      leaseId === '.' || leaseId === '..' ||
      /[\\/\u0000]/.test(leaseId) || /^[A-Za-z]:/.test(leaseId)) {
    return null;
  }
  return `${leaseId}.bin`;
}

// Reads <leaseDir>/<leaseId>.bin. IDs are restricted to one safe filename
// component so encoded URL data cannot traverse directories. Non-regular
// files (including symlinks) are reported as lease_not_found.
export async function createFileLeaseRead(leaseDir: string): Promise<RenderV2LeaseRead> {
  if (typeof leaseDir !== 'string' || leaseDir.length === 0) {
    throw new TypeError('leaseDir must be a non-empty path');
  }
  const root = await realpath(resolve(leaseDir));
  if (!(await lstat(root)).isDirectory()) {
    throw new TypeError(`leaseDir is not a directory: ${root}`);
  }
  return async (leaseId: string): Promise<Uint8Array> => {
    const name = leaseFileName(leaseId);
    if (name === null) {
      throw new RenderV2LeaseReadError('lease_not_found', `invalid leaseId: ${leaseId}`);
    }
    const path = resolve(root, name);
    const rel = relative(root, path);
    if (rel === '' || rel.startsWith('..') || isAbsolute(rel)) {
      throw new RenderV2LeaseReadError('lease_not_found', `lease ${leaseId}: path escapes leaseDir`);
    }
    try {
      const info = await lstat(path);
      if (!info.isFile() || info.isSymbolicLink()) {
        throw new RenderV2LeaseReadError('lease_not_found', `lease ${leaseId}: not a regular lease file`);
      }
      return new Uint8Array(await readFile(path));
    } catch (error) {
      if (error instanceof RenderV2LeaseReadError) throw error;
      const code = (error as {code?: unknown})?.code;
      if (code === 'ENOENT' || code === 'ENOTDIR') {
        throw new RenderV2LeaseReadError('lease_not_found', `lease ${leaseId}: file not found`, error);
      }
      throw new RenderV2LeaseReadError('lease_io_error', `lease ${leaseId}: read failed`, error);
    }
  };
}

export async function createRenderV2Bridge(options: RenderV2BridgeOptions): Promise<RenderV2Bridge> {
  if (typeof options !== 'object' || options === null ||
      typeof options.binary !== 'string' || options.binary.trim().length === 0 ||
      typeof options.leaseDir !== 'string' || options.leaseDir.length === 0 ||
      (options.onPublished !== undefined &&
       typeof options.onPublished !== 'function') ||
      (options.onError !== undefined && typeof options.onError !== 'function')) {
    throw new TypeError('createRenderV2Bridge options are invalid');
  }
  const readLease = await createFileLeaseRead(options.leaseDir);
  const root = await realpath(resolve(options.leaseDir));
  const engine = new RenderV2Engine({
    binary: options.binary,
    ...(options.args === undefined ? {} : {args: options.args}),
    ...(options.env === undefined ? {} : {env: options.env}),
    ...(options.cwd === undefined ? {} : {cwd: options.cwd}),
  });
  try {
    const host = new RenderV2ShellHost({
      engine, readLease,
      ...(options.onPublished === undefined ? {} : {onPublished: options.onPublished}),
      ...(options.onError === undefined ? {} : {onError: options.onError}),
    });
    return {
      engine, host, leaseDir: root,
      close: () => host.close(),
    };
  } catch (error) {
    await engine.terminate().catch(() => {});
    throw error;
  }
}
