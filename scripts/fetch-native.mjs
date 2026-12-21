// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// Fetch verified native artifacts described by captraw.lock.json schema v2.
import {createHash, randomUUID} from 'node:crypto';
import {createReadStream} from 'node:fs';
import {chmod, copyFile, lstat, mkdir, open, realpath, rename, rm, stat, unlink} from 'node:fs/promises';
import {homedir} from 'node:os';
import {dirname, isAbsolute, join, relative, resolve, sep} from 'node:path';
import {fileURLToPath} from 'node:url';
import {parseArgs} from 'node:util';
import {LOCK_FILENAME, getArtifact, readLock} from './captraw-lock.mjs';

const USAGE = [
  'Usage: node scripts/fetch-native.mjs [--root dir] [--target platform-arch]',
  '       [--cache dir] [--out dir] [--offline] [--with-model-packs]',
  '       [--notices file] [--json] [--help]',
  'Downloads only artifacts.<target>.files[] pinned as https URLs in',
  'captraw.lock.json, verifies exact bytes + SHA-256, caches by digest, and',
  'atomically installs relative paths below --out (default build/native).',
].join('\n');
const SHA256 = /^[0-9a-f]{64}$/;
const MAX_REDIRECTS = 5;
export const DEFAULT_TIMEOUT_MS = 120000;

const isMissing = error => error?.code === 'ENOENT';
const errorText = error => error instanceof Error ? error.message : String(error);

async function hashFile(path, expected) {
  const hash = createHash('sha256');
  let count = 0;
  for await (const chunk of createReadStream(path)) {
    count += chunk.length;
    if (count > expected.bytes) return {ok: false, reason: 'exceeds expected byte size'};
    hash.update(chunk);
  }
  const digest = hash.digest('hex');
  if (count !== expected.bytes) return {ok: false, reason: `byte size ${count}, expected ${expected.bytes}`};
  if (digest !== expected.sha256) return {ok: false, reason: 'SHA-256 mismatch'};
  return {ok: true, count, digest};
}

async function validRegularFile(path, expected) {
  try {
    const info = await lstat(path);
    if (!info.isFile() || info.isSymbolicLink()) return false;
  } catch (error) {
    if (isMissing(error)) return false;
    throw error;
  }
  return (await hashFile(path, expected)).ok;
}

function checkedUrl(raw) {
  let url;
  try { url = new URL(raw); }
  catch { throw new Error(`artifact URL is invalid: ${raw}`); }
  if (url.protocol !== 'https:' || !url.hostname || url.username || url.password) {
    throw new Error(`artifact URL must be absolute https:// without credentials: ${raw}`);
  }
  return url;
}

function bodyStream(response) {
  if (!response.body || typeof response.body.getReader !== 'function') {
    throw new Error('artifact response has no readable body stream');
  }
  return response.body.getReader();
}

async function downloadVerified({url, bytes, sha256, destination, fetchImpl, timeoutMs, log}) {
  const tmp = `${destination}.tmp-${randomUUID()}`;
  let handle;
  let reader;
  let current = checkedUrl(url).href;
  try {
    let response;
    for (let redirects = 0;; ++redirects) {
      if (typeof fetchImpl !== 'function') throw new Error('no fetch implementation available');
      response = await fetchImpl(current, {
        method: 'GET', redirect: 'manual',
        headers: {'accept-encoding': 'identity'},
        signal: AbortSignal.timeout(timeoutMs),
      });
      if (![301, 302, 303, 307, 308].includes(response.status)) break;
      if (redirects >= MAX_REDIRECTS) throw new Error(`too many artifact redirects for ${url}`);
      const location = response.headers.get('location');
      if (!location) throw new Error(`redirect ${response.status} without Location for ${url}`);
      const next = new URL(location, current);
      current = checkedUrl(next.href).href;
      await response.body?.cancel().catch(() => {});
      log(`redirect -> ${current}`);
    }
    if (response.status !== 200) throw new Error(`artifact download HTTP ${response.status}: ${url}`);
    const encoding = response.headers.get('content-encoding');
    if (encoding !== null && encoding.toLowerCase() !== 'identity') {
      throw new Error(`unsupported content-encoding "${encoding}" for ${url}`);
    }
    const length = response.headers.get('content-length');
    if (length !== null && (!/^\d+$/.test(length) || Number(length) !== bytes)) {
      throw new Error(`content-length ${length} differs from pinned ${bytes} bytes: ${url}`);
    }
    handle = await open(tmp, 'wx', 0o600);
    reader = bodyStream(response);
    const hash = createHash('sha256');
    let count = 0;
    for (;;) {
      const {done, value} = await reader.read();
      if (done) break;
      if (!(value instanceof Uint8Array)) throw new Error('artifact stream yielded non-bytes chunk');
      count += value.byteLength;
      if (count > bytes) throw new Error(`artifact exceeds pinned ${bytes} bytes: ${url}`);
      hash.update(value);
      let offset = 0;
      while (offset < value.byteLength) {
        const {bytesWritten} = await handle.write(value, offset, value.byteLength - offset);
        if (bytesWritten <= 0) throw new Error('short write to artifact cache');
        offset += bytesWritten;
      }
    }
    if (count !== bytes) throw new Error(`artifact byte size ${count}, expected ${bytes}: ${url}`);
    const digest = hash.digest('hex');
    if (!SHA256.test(sha256) || digest !== sha256) throw new Error(`artifact SHA-256 mismatch: ${url}`);
    await handle.sync();
    await handle.close(); handle = undefined;
    try { await unlink(destination); }
    catch (error) { if (!isMissing(error)) throw error; }
    await rename(tmp, destination);
  } catch (error) {
    if (reader) { try { await reader.cancel(); } catch {} }
    if (handle) { try { await handle.close(); } catch {} }
    try { await unlink(tmp); } catch {}
    throw error;
  }
}

async function cachedArtifact(entry, cacheDir, fetchImpl, timeoutMs, offline, log) {
  if (!SHA256.test(entry.sha256)) throw new Error(`invalid pinned digest for ${entry.path}`);
  await mkdir(cacheDir, {recursive: true});
  const cachePath = join(cacheDir, entry.sha256);
  if (await validRegularFile(cachePath, entry)) {
    log(`cache hit ${entry.path}`);
    return {cachePath, cached: true};
  }
  if (offline) throw new Error(`cache miss or invalid cache entry in offline mode: ${entry.path}`);
  log(`download ${entry.url}`);
  await downloadVerified({...entry, destination: cachePath, fetchImpl, timeoutMs, log});
  if (!await validRegularFile(cachePath, entry)) {
    await unlink(cachePath).catch(() => {});
    throw new Error(`downloaded cache entry failed verification: ${entry.path}`);
  }
  return {cachePath, cached: false};
}

function inside(root, path) {
  const rel = relative(root, path);
  return rel === '' || (!isAbsolute(rel) && rel !== '..' && !rel.startsWith(`..${sep}`));
}

async function safeParents(root, relativePath) {
  const segments = relativePath.split('/').slice(0, -1);
  let current = root;
  for (const segment of segments) {
    current = join(current, segment);
    try {
      const info = await lstat(current);
      if (info.isSymbolicLink() || !info.isDirectory()) {
        throw new Error(`install path component is not a plain directory: ${current}`);
      }
    } catch (error) {
      if (!isMissing(error)) throw error;
      await mkdir(current);
    }
  }
  return current;
}

async function stageFile(source, destination, expected) {
  await mkdir(dirname(destination), {recursive: true});
  await copyFile(source, destination);
  if (!await validRegularFile(destination, expected)) {
    await unlink(destination).catch(() => {});
    throw new Error(`staged artifact verification failed: ${expected.path}`);
  }
  if (process.platform !== 'win32') await chmod(destination, 0o755);
}

async function installAtomically(outDir, entries, cachePaths) {
  await mkdir(outDir, {recursive: true});
  const outReal = await realpath(outDir);
  if (!(await stat(outReal)).isDirectory()) throw new Error(`install target is not a directory: ${outDir}`);
  const stage = join(outReal, `.captraw-staging-${randomUUID()}`);
  const backup = join(stage, '.backup');
  await mkdir(stage);
  await mkdir(backup);
  const installed = [];
  try {
    for (let i = 0; i < entries.length; ++i) {
      await stageFile(cachePaths[i], join(stage, entries[i].path), entries[i]);
    }
    for (let i = 0; i < entries.length; ++i) {
      const entry = entries[i];
      const dest = resolve(outReal, entry.path);
      if (!inside(outReal, dest)) throw new Error(`install path escapes output root: ${entry.path}`);
      await safeParents(outReal, entry.path);
      let hadPrevious = false;
      try {
        const info = await lstat(dest);
        if (info.isSymbolicLink() || !info.isFile()) {
          throw new Error(`install destination is not a regular file: ${entry.path}`);
        }
        const backupDest = join(backup, entry.path);
        await mkdir(dirname(backupDest), {recursive: true});
        await rename(dest, backupDest);
        hadPrevious = true;
      } catch (error) {
        if (!isMissing(error)) throw error;
      }
      try {
        await rename(join(stage, entry.path), dest);
      } catch (error) {
        if (hadPrevious) await rename(join(backup, entry.path), dest).catch(() => {});
        throw error;
      }
      installed.push({entry, dest, backupDest: join(backup, entry.path), hadPrevious});
    }
    await rm(stage, {recursive: true, force: true});
    return installed.map(item => item.dest);
  } catch (error) {
    for (const item of installed.reverse()) {
      await unlink(item.dest).catch(() => {});
      if (item.hadPrevious) await rename(item.backupDest, item.dest).catch(() => {});
    }
    await rm(stage, {recursive: true, force: true}).catch(() => {});
    throw error;
  }
}

export function defaultTarget() {
  return `${process.platform}-${process.arch}`;
}

export function defaultCacheDir() {
  return process.env.CAPTRAW_NATIVE_CACHE || join(homedir(), '.captraw', 'native-cache');
}

export async function fetchNative({
  root = process.cwd(), target = defaultTarget(),
  cacheDir = defaultCacheDir(), outDir = join(resolve(root), 'build', 'native'),
  offline = false, withModelPacks = false, noticesPath = undefined,
  fetchImpl = globalThis.fetch, timeoutMs = DEFAULT_TIMEOUT_MS,
  log = message => process.stdout.write(`${message}\n`),
} = {}) {
  if (typeof root !== 'string' || !root || typeof cacheDir !== 'string' || !cacheDir ||
      typeof outDir !== 'string' || !outDir || typeof target !== 'string' || !target ||
      typeof log !== 'function' || typeof withModelPacks !== 'boolean' ||
      (noticesPath !== undefined && (typeof noticesPath !== 'string' || !noticesPath)) ||
      !Number.isFinite(timeoutMs) || timeoutMs <= 0) {
    throw new TypeError('fetchNative received an invalid option');
  }
  const lock = await readLock(root, LOCK_FILENAME);
  if (noticesPath !== undefined) {
    let info;
    try { info = await lstat(noticesPath); }
    catch (error) { throw new Error(`cannot read notices file ${noticesPath}: ${errorText(error)}`); }
    if (!info.isFile() || info.isSymbolicLink()) {
      throw new Error(`notices path is not a regular file: ${noticesPath}`);
    }
    const hash = createHash('sha256');
    for await (const chunk of createReadStream(noticesPath)) hash.update(chunk);
    const digest = hash.digest('hex');
    if (digest !== lock.noticesSha256) {
      throw new Error(`notices SHA-256 mismatch: expected ${lock.noticesSha256}, got ${digest}`);
    }
  }
  const artifact = getArtifact(lock, target);
  const resolvedCache = resolve(cacheDir);
  const resolvedOut = resolve(outDir);
  const modelById = new Map();
  const modelEntries = [];
  if (withModelPacks) {
    for (const pack of lock.modelPacks ?? []) {
      let item = modelById.get(pack.sha256);
      if (item === undefined) {
        item = {pack, entry: {...pack, path: `models/${pack.sha256}.bin`}};
        modelById.set(pack.sha256, item);
        modelEntries.push(item.entry);
      }
    }
  }
  const allEntries = [...artifact.files, ...modelEntries];
  const cacheResults = [];
  for (const entry of allEntries) {
    cacheResults.push(await cachedArtifact(entry, resolvedCache, fetchImpl, timeoutMs, offline, log));
  }
  const installed = await installAtomically(resolvedOut, allEntries,
    cacheResults.map(result => result.cachePath));
  const nativeCount = artifact.files.length;
  const files = artifact.files.map((entry, index) => ({
    path: entry.path, bytes: entry.bytes, sha256: entry.sha256,
    cachePath: cacheResults[index].cachePath,
    cached: cacheResults[index].cached,
    installedPath: installed[index],
  }));
  for (const file of files) log(`installed ${file.path}`);
  const modelPacks = withModelPacks ? (lock.modelPacks ?? []).map(pack => {
    const index = nativeCount + modelEntries.findIndex(entry => entry.sha256 === pack.sha256);
    return {id: pack.id, bytes: pack.bytes, sha256: pack.sha256,
      installedPath: installed[index], cached: cacheResults[index].cached};
  }) : undefined;
  if (modelPacks) {
    for (const item of new Set(modelPacks.map(pack => pack.installedPath))) {
      log(`installed ${item}`);
    }
  }
  return {schemaVersion: lock.schemaVersion, engineVersion: lock.engineVersion, target,
    cacheDir: resolvedCache, outDir: resolvedOut, files,
    ...(modelPacks === undefined ? {} : {modelPacks}),
    ...(noticesPath === undefined ? {} : {noticesVerified: true})};
}

async function main() {
  let parsed;
  try {
    parsed = parseArgs({options: {
      root: {type: 'string'}, target: {type: 'string'}, cache: {type: 'string'},
      out: {type: 'string'}, offline: {type: 'boolean', default: false},
      'with-model-packs': {type: 'boolean', default: false},
      notices: {type: 'string'},
      json: {type: 'boolean', default: false}, help: {type: 'boolean', default: false},
    }, strict: true, allowPositionals: false});
  } catch (error) {
    process.stderr.write(`${errorText(error)}\n${USAGE}\n`);
    return 2;
  }
  if (parsed.values.help) { process.stdout.write(`${USAGE}\n`); return 0; }
  const root = parsed.values.root ? resolve(parsed.values.root) : process.cwd();
  try {
    const result = await fetchNative({
      root, target: parsed.values.target ?? defaultTarget(),
      cacheDir: parsed.values.cache ? resolve(parsed.values.cache) : defaultCacheDir(),
      outDir: parsed.values.out ? resolve(parsed.values.out) : join(root, 'build', 'native'),
      offline: parsed.values.offline,
      withModelPacks: parsed.values['with-model-packs'],
      ...(parsed.values.notices === undefined ? {} : {noticesPath: resolve(parsed.values.notices)}),
      log: parsed.values.json ? () => {} : undefined,
    });
    if (parsed.values.json) process.stdout.write(`${JSON.stringify(result)}\n`);
    return 0;
  } catch (error) {
    process.stderr.write(`fetch-native: ${errorText(error)}\n`);
    return 1;
  }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  process.exitCode = await main();
}
