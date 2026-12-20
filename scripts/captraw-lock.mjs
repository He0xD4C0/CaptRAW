// SPDX-License-Identifier: GPL-3.0-or-later
//
// captraw.lock.json schemaVersion 2
// ---------------------------------
// The lock manifest lives at the repository root and pins the Core/Libs
// repositories, upstream source pins, the prebuilt native artifacts for each
// platform, the third-party notices digest, and optional model packs. This
// module only reads and verifies such a manifest; it never creates one and
// never downloads a URL.
//
// {
//   "schemaVersion": 2,
//   "engineVersion": "CaptRAW-32_ART-1.26.10_LibRaw-3b20539",  // canonical ENGINE_VERSION, recorded only
//   "protocolMajor": 2,                 // must equal PROTOCOL_MAJOR (currently 2)
//   "abiMajor": 1,                      // must equal CAPTRAW_KERNEL_ABI_MAJOR (currently 1)
//   "repositories": {
//     "core": { "url": "https://example.invalid/captraw-core.git",
//               "commit": "<40 lowercase hex characters>" },
//     "libs": { "url": "https://example.invalid/captraw-libs.git",
//               "commit": "<40 lowercase hex characters>" }
//   },
//   "upstream": {
//     "art": { "url": "https://github.com/artraweditor/ART",
//              "commit": "1e0e12c62e4f329d30bb5624d62a23a663ffbe6b" }
//   },
//   "artifacts": {
//     "win32-x64": {                    // lowercase platform-arch key, e.g. darwin-arm64, linux-x64
//       "files": [
//         { "path": "captraw-engine.exe",       // relative path below root, "/" separators
//           "url": "https://example.invalid/captraw/win32-x64/captraw-engine.exe",
//           "bytes": 12345678,                  // non-negative safe integer, checked against the file
//           "sha256": "<64 lowercase hex characters>" }
//       ]
//     }
//   },
//   "noticesSha256": "<64 lowercase hex characters>",   // release notices manifest digest
//   "modelPacks": [                     // optional; omitted or [] means no separate packs pinned
//     { "id": "segmentation-small", "url": "https://example.invalid/captraw/models/segmentation-small.tar.zst",
//       "bytes": 12345678, "sha256": "<64 lowercase hex characters>" }
//   ]
// }
//
// Validation rules:
// - schemaVersion must be 2. schemaVersion 1 is obsolete and is rejected with
//   a migration message; changing this format again requires a new version.
// - engineVersion is a non-empty token without whitespace. It records the
//   canonical ENGINE_VERSION of the artifacts and is not compared with a
//   hardcoded value here. protocolMajor must be 2 and abiMajor must be 1: this
//   script deliberately uses Node built-ins only and keeps those expected
//   majors as constants. Sync them with PROTOCOL_MAJOR in
//   packages/contracts/render-v2.ts (canonical home: core/protocol) and
//   CAPTRAW_KERNEL_ABI_MAJOR in lib/include/captraw/abi.h (Libs) when either
//   canonical constant changes. Per-module ABI versions are not in this lock.
// - repositories has exactly "core" and "libs"; upstream has exactly "art".
//   Each url is a non-empty string without whitespace; each commit is a full
//   40-character lowercase hex id. v2 pins ART here; other upstream sources
//   are not represented yet and would need a schema revision.
// - artifacts maps target keys to a non-empty "files" array. Every file entry
//   is exactly {path, url, bytes, sha256}: url is an absolute https:// URL;
//   bytes is a non-negative safe integer; sha256 is a 64-character lowercase
//   hex digest; paths are unique within a target.
// - path is relative and uses "/" separators. It must not contain a drive
//   prefix, a leading "/" or "\", control characters, backslashes, or empty,
//   "." or ".." segments. verifyTarget() also resolves symlinks/junctions and
//   refuses files whose real path leaves the verification root. It checks both
//   the actual byte length and SHA-256 of each selected target file. It does
//   not read notices or model packs, fetch URLs, or validate legal text.
// - noticesSha256 is required and has the sha256 format above. It declares the
//   third-party notices manifest/bundle digest for the release; it is not a
//   substitute for the actual notices and license files.
// - modelPacks is optional. When present it is an array (possibly empty) of
//   exactly {id, url, bytes, sha256}; ids are unique non-empty tokens without
//   whitespace. Entries are fetch declarations: this script neither downloads
//   nor hashes local model files.
// - Unknown fields are rejected so typos fail loudly.
//
// CLI (details and the full contract: docs/LOCK-SCHEMA.md):
//   node scripts/captraw-lock.mjs validate --root <dir>
//   node scripts/captraw-lock.mjs verify --root <dir> --target <platform-arch>
//
// Exit codes: 0 success, 1 manifest or artifact verification failure, 2 usage.
import {createReadStream} from 'node:fs';
import {readFile, realpath, stat} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {isAbsolute, relative, resolve, sep} from 'node:path';
import {pathToFileURL} from 'node:url';
import {parseArgs} from 'node:util';

export const LOCK_FILENAME = 'captraw.lock.json';

const SCHEMA_VERSION = 2;
// Hardcoded so the validator has no TypeScript runtime dependency. Sync with
// packages/contracts/render-v2.ts PROTOCOL_MAJOR and
// lib/include/captraw/abi.h CAPTRAW_KERNEL_ABI_MAJOR when either changes.
const EXPECTED_PROTOCOL_MAJOR = 2;
const EXPECTED_KERNEL_ABI_MAJOR = 1;
const COMMIT_PATTERN = /^[0-9a-f]{40}$/;
const SHA256_PATTERN = /^[0-9a-f]{64}$/;
const TARGET_PATTERN = /^[a-z0-9]+(?:-[a-z0-9]+)+$/;
const REPOSITORIES = ['core', 'libs'];
const USAGE = [
  'Usage:',
  '  node scripts/captraw-lock.mjs validate --root <dir>',
  '  node scripts/captraw-lock.mjs verify --root <dir> --target <platform-arch>',
].join('\n');

const isRecord = value => typeof value === 'object' && value !== null && !Array.isArray(value);
const isNonEmptyToken = value => typeof value === 'string' && value.length > 0 && !/\s/.test(value);

function show(value) {
  if (value === undefined) return 'undefined';
  if (typeof value === 'number' && !Number.isFinite(value)) return String(value);
  try { return JSON.stringify(value) ?? String(value); }
  catch { return String(value); }
}

function fail(source, message) {
  throw new Error(`${source}: ${message}`);
}

function rejectUnknownKeys(value, allowed, field, source) {
  for (const key of Object.keys(value)) {
    if (!allowed.includes(key)) fail(source, `${field ? `${field}.` : ''}${key} is not a supported field`);
  }
}

function requireCommit(value, field, source) {
  if (typeof value !== 'string' || !COMMIT_PATTERN.test(value)) {
    fail(source, `${field} must be a 40-character lowercase hexadecimal commit`);
  }
}

function requireSha256(value, field, source) {
  if (typeof value !== 'string' || !SHA256_PATTERN.test(value)) {
    fail(source, `${field} must be a 64-character lowercase hexadecimal SHA-256 digest`);
  }
}

function requireByteSize(value, field, source) {
  if (!Number.isSafeInteger(value) || value < 0) fail(source, `${field} must be a non-negative safe integer (got ${show(value)})`);
}

function requireHttpsUrl(value, field, source) {
  if (!isNonEmptyToken(value) || !/^https:\/\//i.test(value)) {
    fail(source, `${field} must be an absolute https:// URL without whitespace`);
  }
  let url;
  try { url = new URL(value); }
  catch { fail(source, `${field} must be an absolute https:// URL: ${show(value)}`); }
  if (url.protocol !== 'https:' || !url.hostname) fail(source, `${field} must be an absolute https:// URL: ${show(value)}`);
  return value;
}

function requireArtifactPath(value, field, source) {
  if (typeof value !== 'string' || value.length === 0) fail(source, `${field} must be a non-empty relative file path`);
  if (/[\u0000-\u001f\u007f]/.test(value)) fail(source, `${field} must not contain control characters`);
  if (/^[A-Za-z]:/.test(value) || value.startsWith('/') || value.startsWith('\\')) {
    fail(source, `${field} "${value}" must be a relative path (absolute paths are not allowed)`);
  }
  if (value.split(/[\\/]/).includes('..')) fail(source, `${field} "${value}" must not contain ".." traversal segments`);
  if (value.includes('\\')) fail(source, `${field} "${value}" must use forward slashes ("/") instead of backslashes`);
  if (value.split('/').some(segment => segment === '' || segment === '.')) {
    fail(source, `${field} "${value}" must not contain empty or "." path segments`);
  }
  return value;
}

// Throws an Error whose message names the offending field and expectation.
// Returns the manifest unchanged when valid.
export function validateLock(lock, source = LOCK_FILENAME) {
  if (!isRecord(lock)) fail(source, 'lock manifest must be a JSON object');
  if (lock.schemaVersion === 1) {
    fail(source, 'schemaVersion 1 is no longer supported; migrate the lock to schemaVersion 2 (see docs/LOCK-SCHEMA.md)');
  }
  if (lock.schemaVersion !== SCHEMA_VERSION) fail(source, `schemaVersion must be ${SCHEMA_VERSION} (got ${show(lock.schemaVersion)})`);
  rejectUnknownKeys(lock, [
    'schemaVersion', 'engineVersion', 'protocolMajor', 'abiMajor', 'repositories',
    'upstream', 'artifacts', 'noticesSha256', 'modelPacks',
  ], '', source);
  if (!isNonEmptyToken(lock.engineVersion)) {
    fail(source, 'engineVersion must be a non-empty string without whitespace (canonical ENGINE_VERSION)');
  }
  if (lock.protocolMajor !== EXPECTED_PROTOCOL_MAJOR) {
    fail(source, `protocolMajor must be ${EXPECTED_PROTOCOL_MAJOR} (current PROTOCOL_MAJOR; got ${show(lock.protocolMajor)})`);
  }
  if (lock.abiMajor !== EXPECTED_KERNEL_ABI_MAJOR) {
    fail(source, `abiMajor must be ${EXPECTED_KERNEL_ABI_MAJOR} (current CAPTRAW_KERNEL_ABI_MAJOR; got ${show(lock.abiMajor)})`);
  }

  if (!isRecord(lock.repositories)) fail(source, 'repositories must be an object with "core" and "libs"');
  rejectUnknownKeys(lock.repositories, REPOSITORIES, 'repositories', source);
  for (const name of REPOSITORIES) {
    const repository = lock.repositories[name];
    if (!isRecord(repository)) fail(source, `repositories.${name} must be an object with "url" and "commit"`);
    rejectUnknownKeys(repository, ['url', 'commit'], `repositories.${name}`, source);
    if (!isNonEmptyToken(repository.url)) fail(source, `repositories.${name}.url must be a non-empty URL string without whitespace`);
    requireCommit(repository.commit, `repositories.${name}.commit`, source);
  }

  if (!isRecord(lock.upstream)) fail(source, 'upstream must be an object with "art"');
  rejectUnknownKeys(lock.upstream, ['art'], 'upstream', source);
  const art = lock.upstream.art;
  if (!isRecord(art)) fail(source, 'upstream.art must be an object with "url" and "commit"');
  rejectUnknownKeys(art, ['url', 'commit'], 'upstream.art', source);
  if (!isNonEmptyToken(art.url)) fail(source, 'upstream.art.url must be a non-empty URL string without whitespace');
  requireCommit(art.commit, 'upstream.art.commit', source);

  if (!isRecord(lock.artifacts)) fail(source, 'artifacts must be an object keyed by platform-arch (for example "win32-x64")');
  for (const [target, artifact] of Object.entries(lock.artifacts)) {
    if (!TARGET_PATTERN.test(target)) fail(source, `artifacts key "${target}" must be a lowercase platform-arch key such as "win32-x64"`);
    if (!isRecord(artifact)) fail(source, `artifacts.${target} must be an object with a "files" array`);
    rejectUnknownKeys(artifact, ['files'], `artifacts.${target}`, source);
    if (!Array.isArray(artifact.files) || artifact.files.length === 0) fail(source, `artifacts.${target}.files must be a non-empty array`);
    const seen = new Set();
    artifact.files.forEach((entry, index) => {
      const field = `artifacts.${target}.files[${index}]`;
      if (!isRecord(entry)) fail(source, `${field} must be an object with "path", "url", "bytes", and "sha256"`);
      rejectUnknownKeys(entry, ['path', 'url', 'bytes', 'sha256'], field, source);
      requireArtifactPath(entry.path, `${field}.path`, source);
      if (seen.has(entry.path)) fail(source, `${field}.path duplicates "${entry.path}"`);
      seen.add(entry.path);
      requireHttpsUrl(entry.url, `${field}.url`, source);
      requireByteSize(entry.bytes, `${field}.bytes`, source);
      requireSha256(entry.sha256, `${field}.sha256`, source);
    });
  }

  requireSha256(lock.noticesSha256, 'noticesSha256', source);

  if (lock.modelPacks !== undefined) {
    if (!Array.isArray(lock.modelPacks)) fail(source, 'modelPacks must be an array when present');
    const ids = new Set();
    lock.modelPacks.forEach((pack, index) => {
      const field = `modelPacks[${index}]`;
      if (!isRecord(pack)) fail(source, `${field} must be an object with "id", "url", "bytes", and "sha256"`);
      rejectUnknownKeys(pack, ['id', 'url', 'bytes', 'sha256'], field, source);
      if (!isNonEmptyToken(pack.id)) fail(source, `${field}.id must be a non-empty string without whitespace`);
      if (ids.has(pack.id)) fail(source, `${field}.id duplicates "${pack.id}"`);
      ids.add(pack.id);
      requireHttpsUrl(pack.url, `${field}.url`, source);
      requireByteSize(pack.bytes, `${field}.bytes`, source);
      requireSha256(pack.sha256, `${field}.sha256`, source);
    });
  }
  return lock;
}

// Parses JSON text and validates the resulting manifest structure.
export function parseLock(text, source = LOCK_FILENAME) {
  let lock;
  try { lock = JSON.parse(typeof text === 'string' && text.charCodeAt(0) === 0xFEFF ? text.slice(1) : text); }
  catch (error) { fail(source, `lock manifest is not valid JSON: ${error.message}`); }
  return validateLock(lock, source);
}

// Reads <root>/captraw.lock.json and validates its structure. Artifact files
// are not read here.
export async function readLock(root, filename = LOCK_FILENAME) {
  const file = resolve(root, filename);
  let text;
  try { text = await readFile(file, 'utf8'); }
  catch (error) { throw new Error(`cannot read lock file ${file}: ${error.message}`, {cause: error}); }
  return parseLock(text, file);
}

// Returns the {files: [{path, url, bytes, sha256}]} entry for one target.
export function getArtifact(lock, target) {
  if (typeof target !== 'string' || target.length === 0) throw new Error('artifact target must be a non-empty platform-arch string');
  if (!Object.hasOwn(lock.artifacts, target)) {
    const available = Object.keys(lock.artifacts);
    throw new Error(`target "${target}" is not listed in artifacts (available: ${available.length ? available.join(', ') : 'none'})`);
  }
  return lock.artifacts[target];
}

async function digestFile(file) {
  const hash = createHash('sha256');
  let bytes = 0;
  for await (const chunk of createReadStream(file)) { bytes += chunk.length; hash.update(chunk); }
  return {bytes, sha256: hash.digest('hex')};
}

const escapesRoot = path => path === '..' || path.startsWith(`..${sep}`) || isAbsolute(path);

// Validates the manifest, then resolves, measures, and hashes every file of
// one target. Returns {target, files: [{path, bytes, sha256}]}. Throws on the
// first missing file, byte size mismatch, SHA-256 mismatch, non-regular file,
// or path that leaves the root (including through a symlink or junction).
// URLs are not fetched and notices/modelPacks are not read.
export async function verifyTarget({root, target, lock}) {
  if (typeof root !== 'string' || root.length === 0) throw new Error('root must be a non-empty directory path');
  validateLock(lock);
  const artifact = getArtifact(lock, target);
  const rootPath = resolve(root);
  let rootReal;
  try { rootReal = await realpath(rootPath); }
  catch (error) { throw new Error(`cannot resolve root directory ${rootPath}: ${error.message}`, {cause: error}); }

  const files = [];
  for (const entry of artifact.files) {
    const candidate = resolve(rootReal, entry.path);
    const lexical = relative(rootReal, candidate);
    if (lexical === '' || escapesRoot(lexical)) {
      throw new Error(`${target} artifact "${entry.path}" escapes root ${rootReal}`);
    }

    let actual;
    try { actual = await realpath(candidate); }
    catch (error) {
      if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
        throw new Error(`${target} artifact "${entry.path}" is missing under ${rootReal}`, {cause: error});
      }
      throw new Error(`cannot resolve ${target} artifact "${entry.path}" under ${rootReal}: ${error.message}`, {cause: error});
    }
    const resolved = relative(rootReal, actual);
    if (resolved === '' || escapesRoot(resolved)) {
      throw new Error(`${target} artifact "${entry.path}" resolves outside root ${rootReal} (to ${actual})`);
    }

    const info = await stat(actual).catch(error => {
      throw new Error(`cannot inspect ${target} artifact "${entry.path}": ${error.message}`, {cause: error});
    });
    if (!info.isFile()) throw new Error(`${target} artifact "${entry.path}" is not a regular file: ${actual}`);

    if (info.size !== entry.bytes) {
      throw new Error(`${target} artifact "${entry.path}" byte size mismatch: expected ${entry.bytes} bytes, got ${info.size} bytes`);
    }
    const digest = await digestFile(actual).catch(error => {
      throw new Error(`cannot read ${target} artifact "${entry.path}": ${error.message}`, {cause: error});
    });
    if (digest.bytes !== entry.bytes) {
      throw new Error(`${target} artifact "${entry.path}" byte size mismatch: expected ${entry.bytes} bytes, got ${digest.bytes} bytes`);
    }
    if (digest.sha256 !== entry.sha256) {
      throw new Error(`${target} artifact "${entry.path}" SHA-256 mismatch: expected ${entry.sha256}, got ${digest.sha256}`);
    }
    files.push({path: entry.path, bytes: digest.bytes, sha256: digest.sha256});
  }
  return {target, files};
}

// Reads and validates <root>/captraw.lock.json, then verifies the chosen
// target's artifact byte sizes and SHA-256 digests. notices/modelPacks are
// declarations only and are not downloaded or checked against local files.
export async function verifyLock({root, target}) {
  if (typeof root !== 'string' || root.length === 0) throw new Error('root must be a non-empty directory path');
  const lock = await readLock(root);
  const verified = await verifyTarget({root, target, lock});
  return {
    schemaVersion: lock.schemaVersion,
    engineVersion: lock.engineVersion,
    protocolMajor: lock.protocolMajor,
    abiMajor: lock.abiMajor,
    target: verified.target,
    files: verified.files,
  };
}

async function main(argv) {
  let values, positionals;
  try {
    ({values, positionals} = parseArgs({
      args: argv,
      options: {
        root: {type: 'string'},
        target: {type: 'string'},
        help: {type: 'boolean', short: 'h'},
      },
      allowPositionals: true,
    }));
  } catch (error) {
    console.error(`captraw-lock: ${error.message}\n${USAGE}`);
    return 2;
  }
  if (values.help) { console.log(USAGE); return 0; }

  const [command, ...extra] = positionals;
  if (!command || extra.length || (command !== 'validate' && command !== 'verify')) {
    console.error(`captraw-lock: expected one command: validate or verify\n${USAGE}`);
    return 2;
  }
  if (!values.root) { console.error(`captraw-lock: --root <dir> is required\n${USAGE}`); return 2; }
  if (command === 'validate' && values.target !== undefined) { console.error(`captraw-lock: validate does not accept --target\n${USAGE}`); return 2; }
  if (command === 'verify' && !values.target) { console.error(`captraw-lock: verify requires --target <platform-arch>\n${USAGE}`); return 2; }

  const root = resolve(values.root);
  try {
    if (command === 'validate') {
      const lock = await readLock(root);
      console.log(JSON.stringify({
        ok: true, command, root,
        schemaVersion: lock.schemaVersion, engineVersion: lock.engineVersion,
        protocolMajor: lock.protocolMajor, abiMajor: lock.abiMajor,
        targets: Object.keys(lock.artifacts),
      }));
    } else {
      const result = await verifyLock({root, target: values.target});
      console.log(JSON.stringify({
        ok: true, command, root, target: result.target,
        schemaVersion: result.schemaVersion, engineVersion: result.engineVersion,
        protocolMajor: result.protocolMajor, abiMajor: result.abiMajor,
        files: result.files.length,
      }));
    }
    return 0;
  } catch (error) {
    console.error(`captraw-lock: ${error instanceof Error ? error.message : String(error)}`);
    return 1;
  }
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  process.exitCode = await main(process.argv.slice(2));
}
