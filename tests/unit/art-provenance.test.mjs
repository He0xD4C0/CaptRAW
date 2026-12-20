// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdir, mkdtemp, readFile, readdir, rm, symlink, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {
  COMMIT_PATTERN, SCHEMA_VERSION, UPSTREAM_LICENSE, UPSTREAM_PROJECT,
  generateManifest, serializeManifest, validateCommit, validateManifest, verifyManifest, writeManifest,
} from '../../scripts/art-provenance.mjs';

const SCRIPT = resolve(import.meta.dirname, '../../scripts/art-provenance.mjs');
const COMMIT = '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b';
const LINK_UNSUPPORTED = new Set(['EPERM', 'EACCES', 'ENOSYS', 'EINVAL', 'ENOTSUP', 'UNKNOWN']);
const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');
const runCli = (...args) => spawnSync(process.execPath, [SCRIPT, ...args], {encoding: 'utf8'});

// Creates an isolated directory under the system temp directory and removes
// it when the test finishes, including on assertion failure.
async function makeTemp(t) {
  const root = await mkdtemp(join(tmpdir(), 'captraw-art-provenance-'));
  t.after(() => rm(root, {recursive: true, force: true}));
  return root;
}

async function writeFiles(root, files) {
  for (const [path, content] of Object.entries(files)) {
    const file = join(root, ...path.split('/'));
    await mkdir(dirname(file), {recursive: true});
    await writeFile(file, content);
  }
}

async function makeTrees(t, upstreamFiles, patchedFiles, parent) {
  const root = parent ?? await makeTemp(t);
  const upstream = join(root, 'upstream');
  const patched = join(root, 'patched');
  await mkdir(upstream, {recursive: true});
  await mkdir(patched, {recursive: true});
  await writeFiles(upstream, upstreamFiles);
  await writeFiles(patched, patchedFiles);
  return {root, upstream, patched};
}

async function createLinkOrNull(target, linkPath, type) {
  try {
    await symlink(target, linkPath, type);
    return null;
  } catch (error) {
    if (LINK_UNSUPPORTED.has(error.code)) return error;
    throw error;
  }
}

test('identical files stay out of the manifest and provenance metadata is fixed', async t => {
  const binary = Buffer.from([0x00, 0xff, 0x10, 0x42]);
  const upstreamFiles = {
    'src/engine/same.cc': 'int same;\n',
    'LICENSE.txt': 'GPL-3.0-or-later\n',
    'data/lut.bin': binary,
    '.git/config': 'upstream-only git metadata\n',
  };
  const patchedFiles = {
    'src/engine/same.cc': 'int same;\n',
    'LICENSE.txt': 'GPL-3.0-or-later\n',
    'data/lut.bin': Buffer.from(binary),
    '.git/config': 'patched-only git metadata\n',
  };
  const {upstream, patched} = await makeTrees(t, upstreamFiles, patchedFiles);
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  assert.deepEqual(manifest, {
    schemaVersion: SCHEMA_VERSION,
    upstream: {project: UPSTREAM_PROJECT, commit: COMMIT, license: UPSTREAM_LICENSE},
    files: {changed: [], added: [], removed: []},
    counts: {changed: 0, added: 0, removed: 0, total: 0},
  });
  assert.equal(COMMIT_PATTERN.test(COMMIT), true);
  assert.equal(COMMIT_PATTERN.test(COMMIT.toUpperCase()), false);
  assert.equal(validateManifest(manifest), manifest);
});

test('reports changed, added and removed files with streamed SHA-256 digests', async t => {
  const bigOld = Buffer.alloc(200_000, 0x41);
  const bigNew = Buffer.from(bigOld);
  bigNew[bigNew.length - 1] = 0x42;
  const {upstream, patched} = await makeTrees(t, {
    'assets/blob.bin': bigOld,
    'src/engine/changed.cc': 'old\r\n',
    'src/engine/kept.cc': 'unchanged\n',
    'src/engine/removed.cc': 'removed\n',
  }, {
    'assets/blob.bin': bigNew,
    'src/engine/added.cc': 'added\n',
    'src/engine/changed.cc': 'new\n',
    'src/engine/kept.cc': 'unchanged\n',
  });
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  assert.deepEqual(manifest.files.changed, [
    {path: 'assets/blob.bin', upstreamSha256: sha256(bigOld), patchedSha256: sha256(bigNew)},
    {path: 'src/engine/changed.cc', upstreamSha256: sha256('old\r\n'), patchedSha256: sha256('new\n')},
  ]);
  assert.deepEqual(manifest.files.added, [
    {path: 'src/engine/added.cc', upstreamSha256: null, patchedSha256: sha256('added\n')},
  ]);
  assert.deepEqual(manifest.files.removed, [
    {path: 'src/engine/removed.cc', upstreamSha256: sha256('removed\n'), patchedSha256: null},
  ]);
  assert.deepEqual(manifest.counts, {changed: 2, added: 1, removed: 1, total: 4});
  assert.ok(!JSON.stringify(manifest).includes('kept.cc'));
});

test('sorts nested POSIX paths deterministically and skips .git entries at every depth', async t => {
  const changedPaths = [
    'a-b/x.cc',
    'a/c/d.cc',
    'a/x.cc',
    'dir with space/file name.txt',
    'z.cc',
  ];
  const upstreamFiles = {
    'a-b/x.cc': 'u1',
    'a/c/d.cc': 'u2',
    'a/x.cc': 'u3',
    'dir with space/file name.txt': 'u4',
    'z.cc': 'u5',
    'src/engine/b/old.cc': 'old1',
    'src/engine/old.cc': 'old2',
    '.git/config': 'git upstream',
    'nested/.git/HEAD': 'nested git upstream',
  };
  const patchedFiles = {
    'a-b/x.cc': 'p1',
    'a/c/d.cc': 'p2',
    'a/x.cc': 'p3',
    'dir with space/file name.txt': 'p4',
    'z.cc': 'p5',
    'a-b/new.cc': 'new1',
    'a/new/zzz.cc': 'new2',
    '.git/config': 'git patched',
    'nested/.git/HEAD': 'nested git patched',
  };
  const {upstream, patched} = await makeTrees(t, upstreamFiles, patchedFiles);
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  assert.deepEqual(manifest.files.changed.map(entry => entry.path), changedPaths);
  assert.deepEqual(manifest.files.added.map(entry => entry.path), ['a-b/new.cc', 'a/new/zzz.cc']);
  assert.deepEqual(manifest.files.removed.map(entry => entry.path), ['src/engine/b/old.cc', 'src/engine/old.cc']);
  assert.deepEqual(manifest.counts, {changed: 5, added: 2, removed: 2, total: 9});
  for (const group of ['changed', 'added', 'removed']) {
    for (const entry of manifest.files[group]) {
      assert.ok(!entry.path.startsWith('/'));
      assert.ok(!entry.path.includes('\\'));
      assert.ok(!entry.path.split('/').includes('.git'));
    }
  }
  assert.equal(manifest.files.changed[0].upstreamSha256, sha256('u1'));
  assert.equal(manifest.files.changed[0].patchedSha256, sha256('p1'));
  assert.equal(manifest.files.changed[4].patchedSha256, sha256('p5'));
});

test('output is byte-reproducible, path independent, and free of absolute paths or timestamps', async t => {
  const upstreamFiles = {
    'src/engine/change.cc': 'before\n',
    'src/engine/remove.cc': 'remove\n',
    'src/engine/same.cc': 'same\n',
    '.git/HEAD': 'ignored upstream\n',
  };
  const patchedFiles = {
    'src/engine/change.cc': 'after\n',
    'src/engine/same.cc': 'same\n',
    'src/engine/added.cc': 'added\n',
    '.git/HEAD': 'ignored patched\n',
  };
  const first = await makeTrees(t, upstreamFiles, patchedFiles, await makeTemp(t));
  const second = await makeTrees(t, upstreamFiles, patchedFiles, await makeTemp(t));
  const firstManifest = await generateManifest({upstream: first.upstream, patched: first.patched, commit: COMMIT});
  const secondManifest = await generateManifest({upstream: second.upstream, patched: second.patched, commit: COMMIT});

  const outA = join(first.root, 'out-a', 'manifest.json');
  const outB = join(first.root, 'out-b', 'renamed.json');
  const outOther = join(second.root, 'out', 'manifest.json');
  await writeManifest(outA, firstManifest);
  await writeManifest(outB, firstManifest);
  await writeManifest(outOther, secondManifest);

  const bytesA = await readFile(outA);
  const bytesB = await readFile(outB);
  const bytesOther = await readFile(outOther);
  assert.ok(bytesA.equals(bytesB));
  assert.ok(bytesA.equals(bytesOther));

  const text = bytesA.toString('utf8');
  assert.equal(text, serializeManifest(JSON.parse(text)));
  assert.ok(text.endsWith('}\n'));
  assert.ok(!text.includes('\r'));
  assert.ok(!text.includes(first.root));
  assert.ok(!text.includes(second.root));
  assert.ok(!/generatedAt|timestamp/i.test(text));
  assert.deepEqual(Object.keys(JSON.parse(text)), ['schemaVersion', 'upstream', 'files', 'counts']);
});

test('verify checks byte-identical regeneration with upstream and patched side hashes without it', async t => {
  const {upstream, patched} = await makeTrees(t, {
    'a/change.txt': 'old\n',
    'a/remove.txt': 'remove\n',
    'a/same.txt': 'same\n',
  }, {
    'a/added.txt': 'added\n',
    'a/change.txt': 'new\n',
    'a/same.txt': 'same\n',
  });
  const root = dirname(upstream);
  const manifestPath = join(root, 'manifest.json');
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  await writeManifest(manifestPath, manifest);

  const full = await verifyManifest({manifestPath, patched, upstream});
  assert.equal(full.mode, 'full');
  assert.deepEqual(full.manifest, manifest);
  const patchedOnly = await verifyManifest({manifestPath, patched});
  assert.equal(patchedOnly.mode, 'patched');
  assert.deepEqual(patchedOnly.manifest, manifest);

  await writeFile(join(patched, 'a/change.txt'), 'tampered\n');
  await assert.rejects(verifyManifest({manifestPath, patched}), /patched tree file "a\/change\.txt" SHA-256 mismatch: manifest records [0-9a-f]{64}, actual is [0-9a-f]{64}/);
  await assert.rejects(verifyManifest({manifestPath, patched, upstream}), /manifest .*manifest\.json does not match the trees; regenerate it with: node scripts\/art-provenance\.mjs generate/);
  await writeFile(join(patched, 'a/change.txt'), 'new\n');

  await rm(join(patched, 'a/added.txt'));
  await assert.rejects(verifyManifest({manifestPath, patched}), /patched tree is missing "a\/added\.txt", which the manifest lists as added/);
  await writeFile(join(patched, 'a/added.txt'), 'added\n');

  await writeFile(join(patched, 'a/remove.txt'), 'back\n');
  await assert.rejects(verifyManifest({manifestPath, patched}), /patched tree still contains "a\/remove\.txt", which the manifest lists as removed/);
  await rm(join(patched, 'a/remove.txt'));

  assert.equal((await verifyManifest({manifestPath, patched, upstream})).mode, 'full');
  assert.equal((await verifyManifest({manifestPath, patched})).mode, 'patched');
});

test('verify rejects missing, malformed, and tampered manifests', async t => {
  const {upstream, patched} = await makeTrees(t, {'a/change.txt': 'old\n'}, {'a/change.txt': 'new\n'});
  const root = dirname(upstream);
  const manifestPath = join(root, 'manifest.json');
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  await writeManifest(manifestPath, manifest);
  const canonical = await readFile(manifestPath, 'utf8');

  await assert.rejects(verifyManifest({manifestPath: join(root, 'absent.json'), patched}), /manifest file does not exist:/);
  await assert.rejects(verifyManifest({manifestPath: '', patched}), /manifest path \(--manifest\) must be a non-empty file path/);

  const malformed = join(root, 'malformed.json');
  await writeFile(malformed, '{not json');
  await assert.rejects(verifyManifest({manifestPath: malformed, patched}), /is not valid JSON/);

  const wrongTotal = join(root, 'wrong-total.json');
  await writeFile(wrongTotal, canonical.replace('"total": 1', '"total": 2'));
  await assert.rejects(verifyManifest({manifestPath: wrongTotal, patched, upstream}), /counts\.total must equal counts\.changed \+ counts\.added \+ counts\.removed/);

  const wrongCount = join(root, 'wrong-count.json');
  await writeFile(wrongCount, canonical.replace('"changed": 1,', '"changed": 2,'));
  await assert.rejects(verifyManifest({manifestPath: wrongCount, patched}), /counts\.changed must equal files\.changed\.length \(1\)/);

  const unsupportedField = join(root, 'extra-field.json');
  await writeFile(unsupportedField, canonical.replace('"schemaVersion": 1,', '"schemaVersion": 1,\n  "generatedAt": "2026-12-20",'));
  await assert.rejects(verifyManifest({manifestPath: unsupportedField, patched}), /generatedAt is not a supported field/);

  // Valid JSON with non-canonical trailing whitespace fails the full byte comparison.
  const nonCanonical = join(root, 'non-canonical.json');
  await writeFile(nonCanonical, `${canonical}\n`);
  await assert.rejects(verifyManifest({manifestPath: nonCanonical, patched, upstream}), /does not match the trees; regenerate it with:/);
  assert.equal((await verifyManifest({manifestPath: nonCanonical, patched})).mode, 'patched');
});

test('validateManifest rejects malformed structure, paths, digests, ordering and counts', () => {
  const h1 = sha256('one');
  const h2 = sha256('two');
  const makeValid = () => ({
    schemaVersion: 1,
    upstream: {project: 'ART', commit: COMMIT, license: 'GPL-3.0-or-later'},
    files: {
      changed: [{path: 'b.txt', upstreamSha256: h1, patchedSha256: h2}],
      added: [],
      removed: [],
    },
    counts: {changed: 1, added: 0, removed: 0, total: 1},
  });
  const valid = makeValid();
  assert.equal(validateManifest(valid), valid);
  const cases = [
    [m => { m.schemaVersion = 2; }, /schemaVersion must be 1/],
    [m => { m.upstream.project = 'darktable'; }, /upstream\.project must be "ART"/],
    [m => { m.upstream.commit = COMMIT.toUpperCase(); }, /upstream\.commit must be exactly 40 lowercase hexadecimal characters/],
    [m => { m.upstream.license = 'MIT'; }, /upstream\.license must be "GPL-3\.0-or-later"/],
    [m => { m.generatedAt = '2026-12-20'; }, /generatedAt is not a supported field/],
    [m => { m.files.changed[0].path = '../escape.cc'; }, /must not contain empty, "\." or "\.\." path segments/],
    [m => { m.files.changed[0].path = 'src\\file.cc'; }, /must use forward slashes/],
    [m => { m.files.changed[0].path = 'C:/file.cc'; }, /must be a relative path/],
    [m => { m.files.changed[0].path = '/abs/file.cc'; }, /must be a relative path/],
    [m => { m.files.changed[0].upstreamSha256 = null; }, /upstreamSha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
    [m => { m.files.changed[0].patchedSha256 = h2.toUpperCase(); }, /patchedSha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
    [m => { m.files.added.push({path: 'a.txt', upstreamSha256: h1, patchedSha256: h2}); }, /upstreamSha256 must be null for added files/],
    [m => { m.files.removed.push({path: 'h.txt', upstreamSha256: h1, patchedSha256: h2}); }, /patchedSha256 must be null for removed files/],
    [m => { m.files.changed.push({path: 'a.txt', upstreamSha256: h1, patchedSha256: h2}); }, /is duplicated or not sorted/],
    [m => { m.files.changed.push({path: 'b.txt', upstreamSha256: h1, patchedSha256: h2}); }, /is duplicated or not sorted/],
    [m => { m.counts.changed = 2; }, /counts\.changed must equal files\.changed\.length/],
    [m => { m.counts.total = 2; }, /counts\.total must equal/],
  ];
  for (const [mutate, pattern] of cases) {
    const manifest = makeValid();
    mutate(manifest);
    assert.throws(() => validateManifest(manifest), pattern);
  }
});

test('rejects invalid commits before inspecting the trees', async t => {
  const {upstream, patched} = await makeTrees(t, {'a.txt': 'a\n'}, {'a.txt': 'b\n'});
  const invalid = [
    '', 'A'.repeat(40), COMMIT.slice(0, 39), `${COMMIT}0`, 'g'.repeat(40), COMMIT.toUpperCase(), null, 123,
  ];
  for (const commit of invalid) {
    assert.throws(() => validateCommit(commit), /commit must be exactly 40 lowercase hexadecimal characters/);
    await assert.rejects(generateManifest({upstream, patched, commit}), /commit must be exactly 40 lowercase hexadecimal characters/);
  }
  assert.equal(validateCommit(COMMIT), COMMIT);
  await assert.rejects(generateManifest({upstream: join(dirname(upstream), 'missing'), patched, commit: 'BAD'}), /commit must be exactly 40 lowercase hexadecimal characters/);
});

test('rejects missing roots, non-directory roots, and empty paths', async t => {
  const {root, upstream, patched} = await makeTrees(t, {'a.txt': 'a\n'}, {'a.txt': 'b\n'});
  await assert.rejects(generateManifest({upstream: join(root, 'missing'), patched, commit: COMMIT}), /upstream directory does not exist:/);
  await assert.rejects(generateManifest({upstream, patched: join(root, 'missing'), commit: COMMIT}), /patched directory does not exist:/);

  const fileRoot = join(root, 'not-a-directory.txt');
  await writeFile(fileRoot, 'file\n');
  await assert.rejects(generateManifest({upstream: fileRoot, patched, commit: COMMIT}), /upstream path is not a directory:/);
  await assert.rejects(generateManifest({upstream, patched: fileRoot, commit: COMMIT}), /patched path is not a directory:/);
  await assert.rejects(generateManifest({upstream: '', patched, commit: COMMIT}), /upstream path must be a non-empty directory path/);
  await assert.rejects(generateManifest({upstream, patched: '', commit: COMMIT}), /patched path must be a non-empty directory path/);
  await assert.rejects(generateManifest({upstream: 42, patched, commit: COMMIT}), /upstream path must be a non-empty directory path/);
});

test('rejects symlinks, junctions, and non-regular entries instead of following them', async t => {
  const outside = await makeTemp(t);
  const outsideFile = join(outside, 'secret.txt');
  const outsideDir = join(outside, 'secret-dir');
  await writeFile(outsideFile, 'secret\n');
  await mkdir(outsideDir);
  await writeFile(join(outsideDir, 'inside.txt'), 'inside\n');

  const {upstream, patched} = await makeTrees(t, {'src/keep.cc': 'same\n'}, {'src/keep.cc': 'same\n'});
  const root = dirname(upstream);

  const rootLink = join(root, 'root-link');
  const rootLinkError = await createLinkOrNull(upstream, rootLink, 'junction');
  if (rootLinkError) {
    t.skip(`cannot create links on this host (${rootLinkError.code})`);
    return;
  }
  await assert.rejects(generateManifest({upstream: rootLink, patched, commit: COMMIT}), /upstream path must be a real directory, not a symbolic link:/);
  await assert.rejects(generateManifest({upstream, patched: rootLink, commit: COMMIT}), /patched path must be a real directory, not a symbolic link:/);

  let testedInside = false;
  const fileLink = join(upstream, 'linked.cc');
  const fileLinkError = await createLinkOrNull(outsideFile, fileLink, 'file');
  if (!fileLinkError) {
    await assert.rejects(generateManifest({upstream, patched, commit: COMMIT}), /upstream tree contains a symbolic link \(not allowed\): linked\.cc/);
    await rm(fileLink);
    testedInside = true;
  }

  const dirLink = join(patched, 'linked-dir');
  const dirLinkError = await createLinkOrNull(outsideDir, dirLink, 'junction');
  if (!dirLinkError) {
    await assert.rejects(generateManifest({upstream, patched, commit: COMMIT}), /patched tree contains a symbolic link \(not allowed\): linked-dir/);
    await rm(dirLink);
    testedInside = true;
  }
  if (!testedInside) t.skip('cannot create links inside fixture trees on this host');

  if (process.platform !== 'win32') {
    const fifo = join(patched, 'pipe.fifo');
    const made = spawnSync('mkfifo', [fifo], {encoding: 'utf8'});
    if (made.status === 0) {
      await assert.rejects(generateManifest({upstream, patched, commit: COMMIT}), /patched tree contains a non-regular file \(not allowed\): pipe\.fifo/);
      await rm(fifo);
    }
  }
});

test('writeManifest writes a sibling temp file, replaces atomically, and cleans up on failure', async t => {
  const {root, upstream, patched} = await makeTrees(t, {'a.txt': 'upstream\n'}, {'a.txt': 'patched\n'});
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  const expected = serializeManifest(manifest);
  const out = join(root, 'nested', 'manifest.json');

  assert.equal(await writeManifest(out, manifest), resolve(out));
  assert.equal(await readFile(out, 'utf8'), expected);
  assert.deepEqual(await readdir(dirname(out)), ['manifest.json']);

  // Overwrites an existing manifest via rename.
  await writeFile(out, 'stale\n');
  await writeManifest(out, manifest);
  assert.equal(await readFile(out, 'utf8'), expected);
  assert.deepEqual(await readdir(dirname(out)), ['manifest.json']);

  // Invalid manifest is rejected before the existing output is touched.
  await assert.rejects(writeManifest(out, {schemaVersion: 2}), /schemaVersion must be 1/);
  assert.equal(await readFile(out, 'utf8'), expected);
  assert.deepEqual(await readdir(dirname(out)), ['manifest.json']);

  // Rename failure removes the temporary file and reports the target path.
  const blocked = join(root, 'blocked.json');
  await mkdir(blocked);
  await assert.rejects(writeManifest(blocked, manifest), /cannot write manifest to .*blocked\.json:/);
  assert.deepEqual((await readdir(root)).filter(name => name.endsWith('.tmp')), []);
  assert.deepEqual(await readdir(blocked), []);
  assert.equal(await readFile(out, 'utf8'), expected);
});

test('CLI generate and verify exit 0 on success with JSON summaries', async t => {
  const {root, upstream, patched} = await makeTrees(t, {
    'src/engine/old.cc': 'old\n',
    'src/engine/change.cc': 'before\n',
    'src/engine/same.cc': 'same\n',
  }, {
    'src/engine/change.cc': 'after\n',
    'src/engine/same.cc': 'same\n',
    'src/engine/new.cc': 'new\n',
  });
  const out = join(root, 'out', 'manifest.json');
  const generate = runCli('generate', '--upstream', upstream, '--patched', patched, '--commit', COMMIT, '--out', out);
  assert.equal(generate.status, 0, generate.stderr);
  assert.equal(generate.stderr, '');
  assert.deepEqual(JSON.parse(generate.stdout), {
    ok: true,
    command: 'generate',
    out: resolve(out),
    counts: {changed: 1, added: 1, removed: 1, total: 3},
  });
  const manifest = await generateManifest({upstream, patched, commit: COMMIT});
  assert.equal(await readFile(out, 'utf8'), serializeManifest(manifest));
  assert.deepEqual(await readdir(dirname(out)), ['manifest.json']);

  const verifyFull = runCli('verify', '--manifest', out, '--patched', patched, '--upstream', upstream);
  assert.equal(verifyFull.status, 0, verifyFull.stderr);
  assert.deepEqual(JSON.parse(verifyFull.stdout), {
    ok: true,
    command: 'verify',
    mode: 'full',
    commit: COMMIT,
    counts: {changed: 1, added: 1, removed: 1, total: 3},
  });

  const verifyPatched = runCli('verify', '--patched', patched, '--manifest', out);
  assert.equal(verifyPatched.status, 0, verifyPatched.stderr);
  assert.equal(verifyPatched.stderr, '');
  assert.deepEqual(JSON.parse(verifyPatched.stdout), {
    ok: true,
    command: 'verify',
    mode: 'patched',
    commit: COMMIT,
    counts: {changed: 1, added: 1, removed: 1, total: 3},
  });
});

test('CLI failures exit 1 with actionable errors and leave existing outputs untouched', async t => {
  const {root, upstream, patched} = await makeTrees(t, {'a.txt': 'upstream\n'}, {'a.txt': 'patched\n'});
  const out = join(root, 'manifest.json');
  const generated = runCli('generate', '--upstream', upstream, '--patched', patched, '--commit', COMMIT, '--out', out);
  assert.equal(generated.status, 0, generated.stderr);
  const original = await readFile(out);

  // Patched file drift makes verify fail without modifying the manifest.
  await writeFile(join(patched, 'a.txt'), 'tampered\n');
  const drifted = runCli('verify', '--manifest', out, '--patched', patched);
  assert.equal(drifted.status, 1);
  assert.equal(drifted.stdout, '');
  assert.match(drifted.stderr, /^art-provenance: patched tree file "a\.txt" SHA-256 mismatch: manifest records [0-9a-f]{64}, actual is [0-9a-f]{64}/);
  assert.ok((await readFile(out)).equals(original));
  await writeFile(join(patched, 'a.txt'), 'patched\n');

  // Full verify also fails when the manifest is stale relative to regenerated bytes.
  const stale = join(root, 'stale.json');
  await writeFile(stale, `${original.toString('utf8')}\n`);
  const staleRun = runCli('verify', '--manifest', stale, '--patched', patched, '--upstream', upstream);
  assert.equal(staleRun.status, 1);
  assert.match(staleRun.stderr, /^art-provenance: manifest .*stale\.json does not match the trees; regenerate it with: node scripts\/art-provenance\.mjs generate/);
  assert.ok((await readFile(out)).equals(original));

  // Invalid commit exits 1 and does not create or overwrite --out.
  const existing = join(root, 'existing.json');
  await writeFile(existing, 'sentinel\n');
  const badCommit = runCli('generate', '--upstream', upstream, '--patched', patched, '--commit', COMMIT.toUpperCase(), '--out', existing);
  assert.equal(badCommit.status, 1);
  assert.equal(badCommit.stdout, '');
  assert.match(badCommit.stderr, /^art-provenance: commit must be exactly 40 lowercase hexadecimal characters/);
  assert.equal(await readFile(existing, 'utf8'), 'sentinel\n');
  assert.deepEqual((await readdir(root)).filter(name => name.endsWith('.tmp')), []);

  // Missing tree and non-directory roots exit 1.
  const never = join(root, 'never.json');
  const missingDir = runCli('generate', '--upstream', join(root, 'missing'), '--patched', patched, '--commit', COMMIT, '--out', never);
  assert.equal(missingDir.status, 1);
  assert.match(missingDir.stderr, /^art-provenance: upstream directory does not exist:/);
  await assert.rejects(readFile(never), {code: 'ENOENT'});

  const fileRoot = join(root, 'file-root.txt');
  await writeFile(fileRoot, 'plain file\n');
  const nonDirectory = runCli('generate', '--upstream', fileRoot, '--patched', patched, '--commit', COMMIT, '--out', never);
  assert.equal(nonDirectory.status, 1);
  assert.match(nonDirectory.stderr, /^art-provenance: upstream path is not a directory:/);
  await assert.rejects(readFile(never), {code: 'ENOENT'});

  // Malformed manifest exits 1.
  const malformed = join(root, 'malformed.json');
  await writeFile(malformed, '{not json');
  const badJson = runCli('verify', '--manifest', malformed, '--patched', patched);
  assert.equal(badJson.status, 1);
  assert.match(badJson.stderr, /^art-provenance: manifest .*malformed\.json is not valid JSON:/);

  // Symlinked root exits 1 with a non-zero status and an actionable message.
  const rootLink = join(root, 'root-link');
  const linkError = await createLinkOrNull(upstream, rootLink, 'junction');
  if (!linkError) {
    const symlinked = runCli('generate', '--upstream', rootLink, '--patched', patched, '--commit', COMMIT, '--out', never);
    assert.equal(symlinked.status, 1);
    assert.match(symlinked.stderr, /^art-provenance: upstream path must be a real directory, not a symbolic link:/);
    await assert.rejects(readFile(never), {code: 'ENOENT'});
  }
});

test('CLI usage errors exit 2 with usage text and create no output', async t => {
  const {root, upstream, patched} = await makeTrees(t, {'a.txt': 'a\n'}, {'a.txt': 'b\n'});
  const out = join(root, 'manifest.json');
  const cases = [
    [[], /expected exactly one command: generate or verify/],
    [['frobnicate'], /expected exactly one command: generate or verify/],
    [['generate', '--upstream', upstream, '--patched', patched, '--commit', COMMIT], /generate requires --out/],
    [['generate', '--upstream', upstream, '--patched', patched, '--commit', COMMIT, '--out', out, '--manifest', out], /generate does not accept --manifest/],
    [['verify', '--patched', patched], /verify requires --manifest and --patched/],
    [['verify', '--manifest', out], /verify requires --manifest and --patched/],
    [['verify', '--manifest', out, '--patched', patched, '--commit', COMMIT], /verify does not accept --commit or --out/],
    [['verify', '--manifest', out, '--patched', patched, '--out', out], /verify does not accept --commit or --out/],
    [['generate', '--bogus'], /Unknown option '--bogus'/],
    [['generate', '--upstream'], /Option '--upstream <value>' argument missing/],
  ];
  for (const [args, pattern] of cases) {
    const result = runCli(...args);
    assert.equal(result.status, 2, `args: ${args.join(' ')}\nstderr: ${result.stderr}`);
    assert.equal(result.stdout, '', `args: ${args.join(' ')}`);
    assert.match(result.stderr, pattern);
    assert.match(result.stderr, /Usage:/);
  }
  await assert.rejects(readFile(out), {code: 'ENOENT'});
  const help = runCli('--help');
  assert.equal(help.status, 0);
  assert.match(help.stdout, /^Usage:/);
  assert.equal(help.stderr, '');
});
