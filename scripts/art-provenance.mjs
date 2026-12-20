// SPDX-License-Identifier: GPL-3.0-or-later
//
// art-provenance.mjs - reproducible list of files changed in the fixed ART
// source tree. Used to record which GPL upstream files CaptRAW modifies.
//
// Schema (schemaVersion 1), serialized as UTF-8 JSON with two-space indent,
// fixed key order and a trailing LF:
//
// {
//   "schemaVersion": 1,
//   "upstream": {
//     "project": "ART",
//     "commit": "<40 lowercase hex characters>",
//     "license": "GPL-3.0-or-later"
//   },
//   "files": {
//     "changed": [{ "path": "src/engine/dcp.cc", "upstreamSha256": "<64 hex>", "patchedSha256": "<64 hex>" }],
//     "added":   [{ "path": "src/engine/extra.cc", "upstreamSha256": null, "patchedSha256": "<64 hex>" }],
//     "removed": [{ "path": "src/gui/old.cc", "upstreamSha256": "<64 hex>", "patchedSha256": null }]
//   },
//   "counts": { "changed": 1, "added": 1, "removed": 1, "total": 3 }
// }
//
// Paths are normalized relative POSIX paths ("/" separators) sorted by UTF-16
// code unit order. Files whose content hashes match are not listed. Entries
// named ".git" are skipped at every depth. Symbolic links, junctions and
// non-regular files anywhere in either tree are rejected instead of followed.
// The manifest contains no timestamps or absolute paths, so identical trees
// and commit produce byte-identical output.
//
// CLI:
//   node scripts/art-provenance.mjs generate --upstream <ART tree> --patched <patched tree> --commit <40 lowercase hex> --out <manifest.json>
//   node scripts/art-provenance.mjs verify --manifest <manifest.json> --patched <patched tree> [--upstream <ART tree>]
//
// verify with --upstream regenerates the manifest and requires byte-identical
// output. Without --upstream it checks that every "changed"/"added" path
// exists in the patched tree with the recorded SHA-256 and every "removed"
// path is absent.
//
// Exit codes: 0 success, 1 generation/verification failure, 2 usage error.
import {createHash, randomBytes} from 'node:crypto';
import {createReadStream} from 'node:fs';
import {lstat, mkdir, open, readFile, readdir, rename, rm} from 'node:fs/promises';
import {basename, dirname, join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {parseArgs} from 'node:util';

export const SCHEMA_VERSION = 1;
export const UPSTREAM_PROJECT = 'ART';
export const UPSTREAM_LICENSE = 'GPL-3.0-or-later';
export const COMMIT_PATTERN = /^[0-9a-f]{40}$/;
const SHA256_PATTERN = /^[0-9a-f]{64}$/;

const USAGE = [
  'Usage:',
  '  node scripts/art-provenance.mjs generate --upstream <ART upstream tree> --patched <patched tree> --commit <40 lowercase hex> --out <manifest.json>',
  '  node scripts/art-provenance.mjs verify --manifest <manifest.json> --patched <patched tree> [--upstream <ART upstream tree>]',
  '',
  'generate writes a deterministic provenance manifest of files that differ between',
  'the fixed ART source tree and the patched tree. Files named .git are skipped;',
  'symlinks and non-regular files are rejected.',
  'verify with --upstream regenerates the manifest and requires byte-identical output.',
  'verify without --upstream checks the patched side hashes recorded in the manifest.',
  'Exit codes: 0 success, 1 failure, 2 usage error.',
].join('\n');

const isRecord = value => typeof value === 'object' && value !== null && !Array.isArray(value);
const comparePaths = (a, b) => (a < b ? -1 : a > b ? 1 : 0);

function show(value) {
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

export function validateCommit(commit) {
  if (typeof commit !== 'string' || !COMMIT_PATTERN.test(commit)) {
    throw new Error(`commit must be exactly 40 lowercase hexadecimal characters (got ${show(commit)})`);
  }
  return commit;
}

// Rejects a tree root that is missing, not a directory, or itself a symlink.
async function resolveTreeRoot(label, directory) {
  if (typeof directory !== 'string' || directory.length === 0) {
    throw new Error(`${label} path must be a non-empty directory path`);
  }
  const root = resolve(directory);
  let info;
  try { info = await lstat(root); }
  catch (error) {
    if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
      throw new Error(`${label} directory does not exist: ${root}`, {cause: error});
    }
    throw new Error(`cannot inspect ${label} directory ${root}: ${error.message}`, {cause: error});
  }
  if (info.isSymbolicLink()) {
    throw new Error(`${label} path must be a real directory, not a symbolic link: ${root}`);
  }
  if (!info.isDirectory()) {
    throw new Error(`${label} path is not a directory: ${root}`);
  }
  return root;
}

// Recursively lists regular files as normalized POSIX relative paths. Never
// follows symlinks or junctions and rejects any non-regular entry it meets.
async function scanTree(label, root) {
  const files = [];
  async function walk(absoluteDirectory, relativeDirectory) {
    let entries;
    try { entries = await readdir(absoluteDirectory, {withFileTypes: true}); }
    catch (error) {
      throw new Error(`cannot read ${label} directory ${absoluteDirectory}: ${error.message}`, {cause: error});
    }
    entries.sort((a, b) => comparePaths(a.name, b.name));
    for (const entry of entries) {
      if (entry.name === '.git') continue;
      const relativePath = relativeDirectory === '' ? entry.name : `${relativeDirectory}/${entry.name}`;
      const absolutePath = join(absoluteDirectory, entry.name);
      if (entry.isSymbolicLink()) {
        throw new Error(`${label} tree contains a symbolic link (not allowed): ${relativePath} in ${root}`);
      }
      if (entry.isDirectory()) {
        await walk(absolutePath, relativePath);
        continue;
      }
      if (entry.isFile()) {
        files.push({path: relativePath, absolute: absolutePath});
        continue;
      }
      throw new Error(`${label} tree contains a non-regular file (not allowed): ${relativePath} in ${root}`);
    }
  }
  await walk(root, '');
  files.sort((a, b) => comparePaths(a.path, b.path));
  return files;
}

async function sha256File(file, label, relativePath) {
  const hash = createHash('sha256');
  try {
    for await (const chunk of createReadStream(file)) hash.update(chunk);
  } catch (error) {
    throw new Error(`cannot read ${label} file "${relativePath}": ${error.message}`, {cause: error});
  }
  return hash.digest('hex');
}

async function hashTree(label, root) {
  const hashes = new Map();
  for (const file of await scanTree(label, root)) {
    hashes.set(file.path, await sha256File(file.absolute, label, file.path));
  }
  return hashes;
}

// Builds the manifest object without writing anything.
export async function generateManifest({upstream, patched, commit}) {
  validateCommit(commit);
  const upstreamRoot = await resolveTreeRoot('upstream', upstream);
  const patchedRoot = await resolveTreeRoot('patched', patched);
  const upstreamHashes = await hashTree('upstream', upstreamRoot);
  const patchedHashes = await hashTree('patched', patchedRoot);

  const changed = [];
  const added = [];
  const removed = [];

  for (const path of [...upstreamHashes.keys()].sort(comparePaths)) {
    const upstreamSha256 = upstreamHashes.get(path);
    if (!patchedHashes.has(path)) {
      removed.push({path, upstreamSha256, patchedSha256: null});
      continue;
    }
    const patchedSha256 = patchedHashes.get(path);
    if (upstreamSha256 !== patchedSha256) changed.push({path, upstreamSha256, patchedSha256});
  }
  for (const path of [...patchedHashes.keys()].sort(comparePaths)) {
    if (!upstreamHashes.has(path)) {
      added.push({path, upstreamSha256: null, patchedSha256: patchedHashes.get(path)});
    }
  }

  return {
    schemaVersion: SCHEMA_VERSION,
    upstream: {project: UPSTREAM_PROJECT, commit, license: UPSTREAM_LICENSE},
    files: {changed, added, removed},
    counts: {changed: changed.length, added: added.length, removed: removed.length, total: changed.length + added.length + removed.length},
  };
}

export function serializeManifest(manifest) {
  return `${JSON.stringify(manifest, null, 2)}\n`;
}

function validateRelativePath(value, field, source) {
  if (typeof value !== 'string' || value.length === 0) fail(source, `${field} must be a non-empty relative POSIX path`);
  if (/[\u0000-\u001f\u007f]/.test(value)) fail(source, `${field} must not contain control characters`);
  if (value.includes('\\')) fail(source, `${field} "${value}" must use forward slashes ("/") instead of backslashes`);
  if (value.startsWith('/') || /^[A-Za-z]:/.test(value)) fail(source, `${field} "${value}" must be a relative path`);
  if (value.split('/').some(segment => segment === '' || segment === '.' || segment === '..')) {
    fail(source, `${field} "${value}" must not contain empty, "." or ".." path segments`);
  }
  return value;
}

function requireSha256(value, field, source) {
  if (typeof value !== 'string' || !SHA256_PATTERN.test(value)) {
    fail(source, `${field} must be a 64-character lowercase hexadecimal SHA-256 digest`);
  }
  return value;
}

// Validates the manifest structure produced by generateManifest().
export function validateManifest(manifest, source = 'manifest') {
  if (!isRecord(manifest)) fail(source, 'manifest must be a JSON object');
  rejectUnknownKeys(manifest, ['schemaVersion', 'upstream', 'files', 'counts'], '', source);
  if (manifest.schemaVersion !== SCHEMA_VERSION) {
    fail(source, `schemaVersion must be ${SCHEMA_VERSION} (got ${show(manifest.schemaVersion)})`);
  }

  const {upstream} = manifest;
  if (!isRecord(upstream)) fail(source, 'upstream must be an object with "project", "commit" and "license"');
  rejectUnknownKeys(upstream, ['project', 'commit', 'license'], 'upstream', source);
  if (upstream.project !== UPSTREAM_PROJECT) fail(source, `upstream.project must be "${UPSTREAM_PROJECT}"`);
  if (typeof upstream.commit !== 'string' || !COMMIT_PATTERN.test(upstream.commit)) {
    fail(source, 'upstream.commit must be exactly 40 lowercase hexadecimal characters');
  }
  if (upstream.license !== UPSTREAM_LICENSE) fail(source, `upstream.license must be "${UPSTREAM_LICENSE}"`);

  const {files} = manifest;
  if (!isRecord(files)) fail(source, 'files must be an object with "changed", "added" and "removed" arrays');
  rejectUnknownKeys(files, ['changed', 'added', 'removed'], 'files', source);
  for (const group of ['changed', 'added', 'removed']) {
    const entries = files[group];
    if (!Array.isArray(entries)) fail(source, `files.${group} must be an array`);
    let previousPath = null;
    entries.forEach((entry, index) => {
      const field = `files.${group}[${index}]`;
      if (!isRecord(entry)) fail(source, `${field} must be an object with "path", "upstreamSha256" and "patchedSha256"`);
      rejectUnknownKeys(entry, ['path', 'upstreamSha256', 'patchedSha256'], field, source);
      const path = validateRelativePath(entry.path, `${field}.path`, source);
      if (previousPath !== null && comparePaths(previousPath, path) >= 0) {
        fail(source, `${field}.path "${path}" is duplicated or not sorted after "${previousPath}"`);
      }
      previousPath = path;
      if (group === 'added') {
        if (entry.upstreamSha256 !== null) fail(source, `${field}.upstreamSha256 must be null for added files`);
        requireSha256(entry.patchedSha256, `${field}.patchedSha256`, source);
      } else if (group === 'removed') {
        requireSha256(entry.upstreamSha256, `${field}.upstreamSha256`, source);
        if (entry.patchedSha256 !== null) fail(source, `${field}.patchedSha256 must be null for removed files`);
      } else {
        requireSha256(entry.upstreamSha256, `${field}.upstreamSha256`, source);
        requireSha256(entry.patchedSha256, `${field}.patchedSha256`, source);
      }
    });
  }

  const {counts} = manifest;
  if (!isRecord(counts)) fail(source, 'counts must be an object with "changed", "added", "removed" and "total"');
  rejectUnknownKeys(counts, ['changed', 'added', 'removed', 'total'], 'counts', source);
  for (const group of ['changed', 'added', 'removed']) {
    if (counts[group] !== files[group].length) {
      fail(source, `counts.${group} must equal files.${group}.length (${files[group].length})`);
    }
  }
  if (counts.total !== counts.changed + counts.added + counts.removed) {
    fail(source, 'counts.total must equal counts.changed + counts.added + counts.removed');
  }
  return manifest;
}

// Writes the serialized manifest to a sibling temporary file and renames it
// into place, so a failed write never leaves a partial manifest at <out>.
export async function writeManifest(out, manifest) {
  if (typeof out !== 'string' || out.length === 0) throw new Error('output path (--out) must be a non-empty file path');
  validateManifest(manifest);
  const target = resolve(out);
  const directory = dirname(target);
  const temporary = join(directory, `.${basename(target)}.${process.pid}.${randomBytes(6).toString('hex')}.tmp`);
  const content = serializeManifest(manifest);
  let handle;
  try {
    await mkdir(directory, {recursive: true});
    handle = await open(temporary, 'wx');
    await handle.writeFile(content, 'utf8');
    await handle.sync();
    await handle.close();
    handle = undefined;
    await rename(temporary, target);
  } catch (error) {
    if (handle) await handle.close().catch(() => {});
    await rm(temporary, {force: true}).catch(() => {});
    throw new Error(`cannot write manifest to ${target}: ${error.message}`, {cause: error});
  }
  return target;
}

// Verifies a manifest against the patched tree. With `upstream` the manifest
// is regenerated and must match byte for byte; without it only the patched
// side (existence and recorded hashes) can be checked.
export async function verifyManifest({manifestPath, patched, upstream}) {
  if (typeof manifestPath !== 'string' || manifestPath.length === 0) {
    throw new Error('manifest path (--manifest) must be a non-empty file path');
  }
  const file = resolve(manifestPath);
  let raw;
  try { raw = await readFile(file, 'utf8'); }
  catch (error) {
    if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
      throw new Error(`manifest file does not exist: ${file}`, {cause: error});
    }
    throw new Error(`cannot read manifest ${file}: ${error.message}`, {cause: error});
  }
  let manifest;
  try { manifest = JSON.parse(raw); }
  catch (error) { throw new Error(`manifest ${file} is not valid JSON: ${error.message}`, {cause: error}); }
  validateManifest(manifest, file);

  if (upstream !== undefined) {
    const regenerated = await generateManifest({upstream, patched, commit: manifest.upstream.commit});
    if (raw !== serializeManifest(regenerated)) {
      throw new Error(`manifest ${file} does not match the trees; regenerate it with: node scripts/art-provenance.mjs generate --upstream <ART upstream tree> --patched <patched tree> --commit ${manifest.upstream.commit} --out ${file}`);
    }
    return {mode: 'full', manifest};
  }

  const patchedHashes = await hashTree('patched', await resolveTreeRoot('patched', patched));
  const check = (group, entry) => {
    const actual = patchedHashes.get(entry.path);
    if (group === 'removed') {
      if (actual !== undefined) {
        throw new Error(`patched tree still contains "${entry.path}", which the manifest lists as removed`);
      }
      return;
    }
    if (actual === undefined) {
      throw new Error(`patched tree is missing "${entry.path}", which the manifest lists as ${group}`);
    }
    if (actual !== entry.patchedSha256) {
      throw new Error(`patched tree file "${entry.path}" SHA-256 mismatch: manifest records ${entry.patchedSha256}, actual is ${actual}`);
    }
  };
  for (const group of ['changed', 'added', 'removed']) {
    for (const entry of manifest.files[group]) check(group, entry);
  }
  return {mode: 'patched', manifest};
}

async function main(argv) {
  let values, positionals;
  try {
    ({values, positionals} = parseArgs({
      args: argv,
      options: {
        upstream: {type: 'string'},
        patched: {type: 'string'},
        commit: {type: 'string'},
        out: {type: 'string'},
        manifest: {type: 'string'},
        help: {type: 'boolean', short: 'h'},
      },
      allowPositionals: true,
    }));
  } catch (error) {
    console.error(`art-provenance: ${error.message}\n${USAGE}`);
    return 2;
  }
  if (values.help) { console.log(USAGE); return 0; }

  const [command, ...extra] = positionals;
  if (!command || extra.length || (command !== 'generate' && command !== 'verify')) {
    console.error(`art-provenance: expected exactly one command: generate or verify\n${USAGE}`);
    return 2;
  }

  if (command === 'generate') {
    for (const name of ['upstream', 'patched', 'commit', 'out']) {
      if (values[name] === undefined) {
        console.error(`art-provenance: generate requires --${name}\n${USAGE}`);
        return 2;
      }
    }
    if (values.manifest !== undefined) {
      console.error(`art-provenance: generate does not accept --manifest\n${USAGE}`);
      return 2;
    }
    try {
      const manifest = await generateManifest({upstream: values.upstream, patched: values.patched, commit: values.commit});
      const out = await writeManifest(values.out, manifest);
      console.log(JSON.stringify({ok: true, command, out, counts: manifest.counts}));
      return 0;
    } catch (error) {
      console.error(`art-provenance: ${error instanceof Error ? error.message : String(error)}`);
      return 1;
    }
  }

  if (values.manifest === undefined || values.patched === undefined) {
    console.error(`art-provenance: verify requires --manifest and --patched\n${USAGE}`);
    return 2;
  }
  if (values.commit !== undefined || values.out !== undefined) {
    console.error(`art-provenance: verify does not accept --commit or --out\n${USAGE}`);
    return 2;
  }
  try {
    const {mode, manifest} = await verifyManifest({manifestPath: values.manifest, patched: values.patched, upstream: values.upstream});
    console.log(JSON.stringify({ok: true, command, mode, commit: manifest.upstream.commit, counts: manifest.counts}));
    return 0;
  } catch (error) {
    console.error(`art-provenance: ${error instanceof Error ? error.message : String(error)}`);
    return 1;
  }
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  process.exitCode = await main(process.argv.slice(2));
}
