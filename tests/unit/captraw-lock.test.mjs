// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdir, mkdtemp, rm, symlink, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {
  LOCK_FILENAME, getArtifact, parseLock, readLock, validateLock, verifyLock, verifyTarget,
} from '../../scripts/captraw-lock.mjs';

const CORE_URL = 'https://example.invalid/captraw-core.git';
const LIBS_URL = 'https://example.invalid/captraw-libs.git';
const CORE_COMMIT = '0123456789abcdef0123456789abcdef01234567';
const LIBS_COMMIT = 'fedcba9876543210fedcba9876543210fedcba98';
const ART_URL = 'https://github.com/artraweditor/ART';
const ART_COMMIT = '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b';
const ENGINE_VERSION = 'CaptRAW-32_ART-1.26.10_LibRaw-3b20539';
const NOTICES_SHA256 = 'd'.repeat(64);
const MODEL_PACK = {
  id: 'segmentation-sam2.1-small',
  url: 'https://example.invalid/captraw/models/segmentation-small.tar.zst',
  bytes: 4096,
  sha256: 'c'.repeat(64),
};
const ENGINE = Buffer.from('captraw-engine fixture\n');
const KERNEL = Buffer.from('captraw-kernel fixture\n');
const LINUX_ENGINE = Buffer.from('captraw-engine linux fixture\n');
const ARTIFACT_FILES = {
  'captraw-engine.exe': ENGINE,
  'libs/captraw-kernel.dll': KERNEL,
  'bin/captraw-engine': LINUX_ENGINE,
};
const SCRIPT = resolve(import.meta.dirname, '../../scripts/captraw-lock.mjs');
const cli = (...args) => spawnSync(process.execPath, [SCRIPT, ...args], {encoding: 'utf8'});
const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');

function artifactFile(path, url) {
  const bytes = ARTIFACT_FILES[path];
  return {path, url, bytes: bytes.length, sha256: sha256(bytes)};
}

function validLock() {
  return {
    schemaVersion: 2,
    engineVersion: ENGINE_VERSION,
    protocolMajor: 2,
    abiMajor: 1,
    repositories: {
      core: {url: CORE_URL, commit: CORE_COMMIT},
      libs: {url: LIBS_URL, commit: LIBS_COMMIT},
    },
    upstream: {
      art: {url: ART_URL, commit: ART_COMMIT},
    },
    artifacts: {
      'win32-x64': {files: [
        artifactFile('captraw-engine.exe', 'https://example.invalid/captraw/win32-x64/captraw-engine.exe'),
        artifactFile('libs/captraw-kernel.dll', 'https://example.invalid/captraw/win32-x64/libs/captraw-kernel.dll'),
      ]},
      'linux-x64': {files: [
        artifactFile('bin/captraw-engine', 'https://example.invalid/captraw/linux-x64/bin/captraw-engine'),
      ]},
    },
    noticesSha256: NOTICES_SHA256,
    modelPacks: [{...MODEL_PACK}],
  };
}

function v1Lock() {
  return {
    schemaVersion: 1,
    protocolMajor: 2,
    abiMajor: 1,
    repositories: {
      core: {url: CORE_URL, commit: CORE_COMMIT},
      libs: {url: LIBS_URL, commit: LIBS_COMMIT},
    },
    artifacts: {
      'win32-x64': {files: [{path: 'captraw-engine.exe', sha256: sha256(ENGINE)}]},
    },
  };
}

// Creates an isolated fixture directory under the system temp directory and
// registers its cleanup for the end of the test (also on failure).
async function makeRoot(t, files = ARTIFACT_FILES) {
  const root = await mkdtemp(join(tmpdir(), 'captraw-lock-tool-'));
  t.after(() => rm(root, {recursive: true, force: true}));
  for (const [path, bytes] of Object.entries(files)) {
    const file = join(root, ...path.split('/'));
    await mkdir(dirname(file), {recursive: true});
    await writeFile(file, bytes);
  }
  return root;
}

async function writeLock(root, lock = validLock()) {
  await writeFile(join(root, LOCK_FILENAME), JSON.stringify(lock, null, 2) + '\n');
}

test('valid v2 manifest passes schema validation, parsing, and reading', async t => {
  const lock = validLock();
  assert.equal(validateLock(lock), lock);
  assert.deepEqual(parseLock(JSON.stringify(lock)), lock);
  assert.deepEqual(parseLock('\uFEFF' + JSON.stringify(lock)), lock);

  const withoutPacks = validLock();
  delete withoutPacks.modelPacks;
  assert.doesNotThrow(() => validateLock(withoutPacks));
  const emptyPacks = validLock();
  emptyPacks.modelPacks = [];
  assert.doesNotThrow(() => validateLock(emptyPacks));
  const otherEngine = validLock();
  otherEngine.engineVersion = 'CaptRAW-33_ART-1.26.10_LibRaw-3b20539';
  assert.doesNotThrow(() => validateLock(otherEngine));

  const root = await makeRoot(t);
  await writeLock(root, lock);
  assert.deepEqual(await readLock(root), lock);
  assert.deepEqual(getArtifact(lock, 'win32-x64'), lock.artifacts['win32-x64']);
});

test('verifyTarget and verifyLock check file bytes and SHA-256 for the requested target', async t => {
  const root = await makeRoot(t);
  const lock = validLock();
  await writeLock(root, lock);
  const verifiedFields = files => files.map(({path, bytes, sha256}) => ({path, bytes, sha256}));

  assert.deepEqual(await verifyTarget({root, target: 'win32-x64', lock}), {
    target: 'win32-x64',
    files: verifiedFields(lock.artifacts['win32-x64'].files),
  });
  assert.deepEqual(await verifyLock({root, target: 'linux-x64'}), {
    schemaVersion: 2,
    engineVersion: ENGINE_VERSION,
    protocolMajor: 2,
    abiMajor: 1,
    target: 'linux-x64',
    files: verifiedFields(lock.artifacts['linux-x64'].files),
  });
});

test('rejects unsupported schemaVersion, including legacy v1 locks', () => {
  const legacy = validLock();
  legacy.schemaVersion = 1;
  assert.throws(() => validateLock(legacy), /schemaVersion 1 is no longer supported; migrate the lock to schemaVersion 2/);

  const cases = [
    [lock => { lock.schemaVersion = 3; }, /schemaVersion must be 2 \(got 3\)/],
    [lock => { delete lock.schemaVersion; }, /schemaVersion must be 2/],
    [lock => { lock.schemaVersion = '2'; }, /schemaVersion must be 2/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
});

test('rejects invalid engineVersion, protocolMajor, and abiMajor', () => {
  const cases = [
    [lock => { delete lock.engineVersion; }, /engineVersion must be a non-empty string without whitespace/],
    [lock => { lock.engineVersion = ''; }, /engineVersion must be a non-empty string without whitespace/],
    [lock => { lock.engineVersion = '   '; }, /engineVersion must be a non-empty string without whitespace/],
    [lock => { lock.engineVersion = 'CaptRAW 32'; }, /engineVersion must be a non-empty string without whitespace/],
    [lock => { lock.engineVersion = 32; }, /engineVersion must be a non-empty string without whitespace/],
    [lock => { lock.protocolMajor = 1; }, /protocolMajor must be 2/],
    [lock => { lock.protocolMajor = 3; }, /protocolMajor must be 2/],
    [lock => { lock.protocolMajor = '2'; }, /protocolMajor must be 2/],
    [lock => { delete lock.protocolMajor; }, /protocolMajor must be 2/],
    [lock => { lock.abiMajor = 0; }, /abiMajor must be 1/],
    [lock => { lock.abiMajor = 2; }, /abiMajor must be 1/],
    [lock => { lock.abiMajor = '1'; }, /abiMajor must be 1/],
    [lock => { delete lock.abiMajor; }, /abiMajor must be 1/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
});

test('rejects malformed repository pins and URLs', () => {
  const cases = [
    [lock => { lock.repositories.core.commit = CORE_COMMIT.toUpperCase(); }, /repositories\.core\.commit must be a 40-character lowercase hexadecimal commit/],
    [lock => { lock.repositories.core.commit = CORE_COMMIT.slice(0, 39); }, /repositories\.core\.commit/],
    [lock => { lock.repositories.libs.commit = 'g'.repeat(40); }, /repositories\.libs\.commit/],
    [lock => { lock.repositories.libs.commit = LIBS_COMMIT + '0'; }, /repositories\.libs\.commit/],
    [lock => { lock.repositories.libs.commit = 123; }, /repositories\.libs\.commit/],
    [lock => { delete lock.repositories.core; }, /repositories\.core must be an object/],
    [lock => { lock.repositories = []; }, /repositories must be an object/],
    [lock => { delete lock.repositories; }, /repositories must be an object/],
    [lock => { lock.repositories.core.url = ''; }, /repositories\.core\.url must be a non-empty URL string without whitespace/],
    [lock => { lock.repositories.libs.url = 'https://example.invalid/a b'; }, /repositories\.libs\.url must be a non-empty URL string without whitespace/],
    [lock => { delete lock.repositories.core.url; }, /repositories\.core\.url/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
});

test('rejects missing or malformed upstream pins', () => {
  const cases = [
    [lock => { delete lock.upstream; }, /upstream must be an object with "art"/],
    [lock => { lock.upstream = []; }, /upstream must be an object with "art"/],
    [lock => { delete lock.upstream.art; }, /upstream\.art must be an object with "url" and "commit"/],
    [lock => { lock.upstream.art = []; }, /upstream\.art must be an object with "url" and "commit"/],
    [lock => { delete lock.upstream.art.url; }, /upstream\.art\.url must be a non-empty URL string without whitespace/],
    [lock => { lock.upstream.art.url = ''; }, /upstream\.art\.url/],
    [lock => { lock.upstream.art.url = 'https://github.com/artraweditor/ART '; }, /upstream\.art\.url/],
    [lock => { lock.upstream.art.url = 42; }, /upstream\.art\.url/],
    [lock => { delete lock.upstream.art.commit; }, /upstream\.art\.commit must be a 40-character lowercase hexadecimal commit/],
    [lock => { lock.upstream.art.commit = ART_COMMIT.toUpperCase(); }, /upstream\.art\.commit/],
    [lock => { lock.upstream.art.commit = ART_COMMIT.slice(0, 39); }, /upstream\.art\.commit/],
    [lock => { lock.upstream.art.commit = ART_COMMIT + '0'; }, /upstream\.art\.commit/],
    [lock => { lock.upstream.art.commit = 'z'.repeat(40); }, /upstream\.art\.commit/],
    [lock => { lock.upstream.art.note = 'x'; }, /upstream\.art\.note is not a supported field/],
    [lock => { lock.upstream.libraw = {url: 'https://example.invalid/libraw.git', commit: 'a'.repeat(40)}; }, /upstream\.libraw is not a supported field/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
});

test('rejects malformed lock, artifact, and file shapes', () => {
  const cases = [
    [lock => { lock.extra = true; }, /extra is not a supported field/],
    [lock => { delete lock.artifacts; }, /artifacts must be an object/],
    [lock => { lock.artifacts = []; }, /artifacts must be an object/],
    [lock => { lock.artifacts['Win32_x64'] = {files: []}; }, /artifacts key "Win32_x64" must be a lowercase platform-arch key/],
    [lock => { lock.artifacts['win32-x64'] = []; }, /artifacts\.win32-x64 must be an object with a "files" array/],
    [lock => { delete lock.artifacts['win32-x64'].files; }, /artifacts\.win32-x64\.files must be a non-empty array/],
    [lock => { lock.artifacts['win32-x64'].files = {}; }, /artifacts\.win32-x64\.files must be a non-empty array/],
    [lock => { lock.artifacts['win32-x64'].files = []; }, /artifacts\.win32-x64\.files must be a non-empty array/],
    [lock => { lock.artifacts['win32-x64'].files[0] = 'x'; }, /files\[0\] must be an object with "path", "url", "bytes", and "sha256"/],
    [lock => { delete lock.artifacts['win32-x64'].files[0].sha256; }, /files\[0\]\.sha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
    [lock => { lock.artifacts['win32-x64'].files[0].sha256 = sha256(ENGINE).toUpperCase(); }, /files\[0\]\.sha256/],
    [lock => { lock.artifacts['win32-x64'].files[0].sha256 = sha256(ENGINE).slice(0, 63); }, /files\[0\]\.sha256/],
    [lock => { lock.artifacts['win32-x64'].files[1].path = 'captraw-engine.exe'; }, /files\[1\]\.path duplicates "captraw-engine\.exe"/],
    [lock => { lock.artifacts['win32-x64'].files[0].note = 'x'; }, /files\[0\]\.note is not a supported field/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
  assert.throws(() => validateLock(null), /lock manifest must be a JSON object/);
  assert.throws(() => parseLock('{not json'), /lock manifest is not valid JSON/);
});

test('rejects invalid artifact URLs and byte counts', () => {
  const badUrls = [
    [lock => { delete lock.artifacts['win32-x64'].files[0].url; }, 'url missing'],
    ...['', 'captraw-engine.exe', 'http://example.invalid/engine.exe', 'file:///C:/CaptRAW/engine.exe',
      'ftp://example.invalid/engine.exe', 'https://example.invalid/a b', 'https://exa mple.invalid/engine.exe',
      'https://', 'https://exa[mple.invalid/engine.exe', 'javascript:alert(1)',
    ].map(url => [lock => { lock.artifacts['win32-x64'].files[0].url = url; }, `url ${JSON.stringify(url)}`]),
    [lock => { lock.artifacts['win32-x64'].files[0].url = 42; }, 'url 42'],
  ];
  for (const [mutate, label] of badUrls) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), /files\[0\]\.url must be an absolute https:\/\/ URL/, label);
  }

  const badByteCounts = [
    [lock => { delete lock.artifacts['win32-x64'].files[0].bytes; }, 'bytes missing'],
    ...[-1, 1.5, '3', null, Number.MAX_SAFE_INTEGER + 1, Number.POSITIVE_INFINITY, Number.NaN]
      .map(bytes => [lock => { lock.artifacts['win32-x64'].files[0].bytes = bytes; }, `bytes ${String(bytes)}`]),
  ];
  for (const [mutate, label] of badByteCounts) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), /files\[0\]\.bytes must be a non-negative safe integer/, label);
  }

  const edge = validLock();
  edge.artifacts['win32-x64'].files[0].url = 'https://example.invalid/captraw/engine.exe?download=1';
  edge.artifacts['win32-x64'].files[0].bytes = 0;
  assert.doesNotThrow(() => validateLock(edge));
});

test('rejects absolute paths and traversal in artifact entries', () => {
  const cases = [
    ['/etc/passwd', /absolute paths are not allowed/],
    ['/captraw-engine', /absolute paths are not allowed/],
    ['\\\\server\\share\\engine.dll', /absolute paths are not allowed/],
    ['C:\\CaptRAW\\engine.dll', /absolute paths are not allowed/],
    ['C:engine.dll', /absolute paths are not allowed/],
    ['../outside.dll', /must not contain "\.\." traversal segments/],
    ['libs/../../outside.dll', /must not contain "\.\." traversal segments/],
    ['..\\outside.dll', /must not contain "\.\." traversal segments/],
    ['libs/..', /must not contain "\.\." traversal segments/],
    ['libs\\kernel.dll', /must use forward slashes/],
    ['.', /must not contain empty or "\." path segments/],
    ['./engine.dll', /must not contain empty or "\." path segments/],
    ['libs//kernel.dll', /must not contain empty or "\." path segments/],
    ['libs/', /must not contain empty or "\." path segments/],
    ['', /must be a non-empty relative file path/],
    [42, /must be a non-empty relative file path/],
    ['libs/\u0000kernel.dll', /must not contain control characters/],
  ];
  for (const [path, pattern] of cases) {
    const lock = validLock();
    lock.artifacts['win32-x64'].files[0].path = path;
    assert.throws(() => validateLock(lock), pattern, `path ${JSON.stringify(path)}`);
  }
  const lock = validLock();
  lock.artifacts['win32-x64'].files[0].path = '..not-a-traversal/engine.dll';
  assert.doesNotThrow(() => validateLock(lock));
});

test('requires a lowercase SHA-256 notices digest', () => {
  for (const value of [undefined, '', null, 42, NOTICES_SHA256.toUpperCase(), NOTICES_SHA256.slice(0, 63), 'g'.repeat(64), NOTICES_SHA256 + '0']) {
    const lock = validLock();
    if (value === undefined) delete lock.noticesSha256;
    else lock.noticesSha256 = value;
    assert.throws(() => validateLock(lock), /noticesSha256 must be a 64-character lowercase hexadecimal SHA-256 digest/, `noticesSha256 ${String(value)}`);
  }
});

test('rejects malformed modelPacks and duplicate ids', () => {
  for (const value of [null, {}, 'x', 1, true]) {
    const lock = validLock();
    lock.modelPacks = value;
    assert.throws(() => validateLock(lock), /modelPacks must be an array when present/, `modelPacks ${String(value)}`);
  }

  const cases = [
    [lock => { lock.modelPacks[0] = 'x'; }, /modelPacks\[0\] must be an object with "id", "url", "bytes", and "sha256"/],
    [lock => { delete lock.modelPacks[0].id; }, /modelPacks\[0\]\.id must be a non-empty string without whitespace/],
    [lock => { lock.modelPacks[0].id = ''; }, /modelPacks\[0\]\.id must be a non-empty string without whitespace/],
    [lock => { lock.modelPacks[0].id = 'bad id'; }, /modelPacks\[0\]\.id must be a non-empty string without whitespace/],
    [lock => { lock.modelPacks[0].id = 7; }, /modelPacks\[0\]\.id must be a non-empty string without whitespace/],
    [lock => { delete lock.modelPacks[0].url; }, /modelPacks\[0\]\.url must be an absolute https:\/\/ URL/],
    [lock => { lock.modelPacks[0].url = 'file:///C:/models/a.onnx'; }, /modelPacks\[0\]\.url must be an absolute https:\/\/ URL/],
    [lock => { lock.modelPacks[0].url = 'http://example.invalid/models/a.onnx'; }, /modelPacks\[0\]\.url must be an absolute https:\/\/ URL/],
    [lock => { lock.modelPacks[0].url = 'https://example.invalid/a b'; }, /modelPacks\[0\]\.url must be an absolute https:\/\/ URL/],
    [lock => { delete lock.modelPacks[0].bytes; }, /modelPacks\[0\]\.bytes must be a non-negative safe integer/],
    [lock => { lock.modelPacks[0].bytes = -1; }, /modelPacks\[0\]\.bytes must be a non-negative safe integer/],
    [lock => { lock.modelPacks[0].bytes = '4096'; }, /modelPacks\[0\]\.bytes must be a non-negative safe integer/],
    [lock => { lock.modelPacks[0].bytes = 1.5; }, /modelPacks\[0\]\.bytes must be a non-negative safe integer/],
    [lock => { lock.modelPacks[0].bytes = Number.MAX_SAFE_INTEGER + 1; }, /modelPacks\[0\]\.bytes must be a non-negative safe integer/],
    [lock => { delete lock.modelPacks[0].sha256; }, /modelPacks\[0\]\.sha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
    [lock => { lock.modelPacks[0].sha256 = MODEL_PACK.sha256.toUpperCase(); }, /modelPacks\[0\]\.sha256/],
    [lock => { lock.modelPacks[0].sha256 = MODEL_PACK.sha256.slice(0, 63); }, /modelPacks\[0\]\.sha256/],
    [lock => { lock.modelPacks[0].note = 'x'; }, /modelPacks\[0\]\.note is not a supported field/],
    [lock => { lock.modelPacks.push({...MODEL_PACK}); }, /modelPacks\[1\]\.id duplicates "segmentation-sam2\.1-small"/],
    [lock => { lock.modelPacks.push({...MODEL_PACK, id: 'other', bytes: -1}); }, /modelPacks\[1\]\.bytes must be a non-negative safe integer/],
  ];
  for (const [mutate, pattern] of cases) {
    const lock = validLock();
    mutate(lock);
    assert.throws(() => validateLock(lock), pattern);
  }
});

test('verifyLock reports missing artifact files', async t => {
  const files = {...ARTIFACT_FILES};
  delete files['captraw-engine.exe'];
  delete files['bin/captraw-engine'];
  const root = await makeRoot(t, files);
  await writeLock(root);

  await assert.rejects(verifyLock({root, target: 'win32-x64'}), /win32-x64 artifact "captraw-engine\.exe" is missing under/);
  await assert.rejects(verifyTarget({root, target: 'linux-x64', lock: validLock()}), /linux-x64 artifact "bin\/captraw-engine" is missing under/);
});

test('verifyLock reports artifact byte size mismatches before hashing', async t => {
  const tampered = Buffer.concat([ENGINE, Buffer.from('x')]);
  const root = await makeRoot(t, {...ARTIFACT_FILES, 'captraw-engine.exe': tampered});
  await writeLock(root);

  const error = await verifyLock({root, target: 'win32-x64'}).then(
    () => assert.fail('expected byte size mismatch'),
    caught => caught,
  );
  assert.match(error.message, /win32-x64 artifact "captraw-engine\.exe" byte size mismatch/);
  assert.match(error.message, new RegExp(`expected ${ENGINE.length} bytes, got ${tampered.length} bytes`));
  assert.doesNotMatch(error.message, /SHA-256 mismatch/);
});

test('verifyLock reports SHA-256 mismatches with expected and actual digests', async t => {
  const tampered = Buffer.from(KERNEL);
  tampered[0] ^= 0x20;
  assert.equal(tampered.length, KERNEL.length);
  const root = await makeRoot(t, {...ARTIFACT_FILES, 'libs/captraw-kernel.dll': tampered});
  await writeLock(root);

  const error = await verifyLock({root, target: 'win32-x64'}).then(
    () => assert.fail('expected SHA-256 mismatch'),
    caught => caught,
  );
  assert.doesNotMatch(error.message, /byte size mismatch/);
  assert.match(error.message, /win32-x64 artifact "libs\/captraw-kernel\.dll" SHA-256 mismatch/);
  assert.match(error.message, new RegExp(`expected ${sha256(KERNEL)}`));
  assert.match(error.message, new RegExp(`got ${sha256(tampered)}`));
});

test('readLock reports a missing manifest', async t => {
  const root = await makeRoot(t, {});
  await assert.rejects(readLock(root), error => {
    assert.match(error.message, /cannot read lock file/);
    assert.ok(error.message.includes(LOCK_FILENAME));
    return true;
  });
});

test('verification names the missing target and available targets', async t => {
  const root = await makeRoot(t);
  const lock = validLock();
  await writeLock(root, lock);
  const expected = /target "darwin-arm64" is not listed in artifacts \(available: win32-x64, linux-x64\)/;

  assert.throws(() => getArtifact(lock, 'darwin-arm64'), expected);
  await assert.rejects(verifyLock({root, target: 'darwin-arm64'}), expected);
});

test('verification refuses artifact paths that escape through a symlink', async t => {
  const root = await makeRoot(t, {});
  const outside = await mkdtemp(join(tmpdir(), 'captraw-lock-tool-outside-'));
  t.after(() => rm(outside, {recursive: true, force: true}));
  const bytes = Buffer.from('outside file\n');
  await writeFile(join(outside, 'engine.exe'), bytes);
  await mkdir(join(root, 'libs'));
  try {
    await symlink(outside, join(root, 'libs', 'linked'), 'junction');
  } catch (error) {
    if (['EPERM', 'EACCES', 'ENOSYS', 'ENOTSUP', 'UNKNOWN'].includes(error.code)) {
      t.skip(`symlinks are unavailable here: ${error.code}`);
      return;
    }
    throw error;
  }

  const lock = validLock();
  lock.artifacts['win32-x64'].files = [{
    path: 'libs/linked/engine.exe',
    url: 'https://example.invalid/captraw/win32-x64/engine.exe',
    bytes: bytes.length,
    sha256: sha256(bytes),
  }];
  await writeLock(root, lock);
  await assert.rejects(verifyLock({root, target: 'win32-x64'}), /resolves outside root/);
});

test('CLI validate checks the manifest without reading artifact files', async t => {
  const root = await makeRoot(t, {});
  await writeLock(root);
  const result = cli('validate', '--root', root);
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stderr, '');
  assert.deepEqual(JSON.parse(result.stdout), {
    ok: true,
    command: 'validate',
    root: resolve(root),
    schemaVersion: 2,
    engineVersion: ENGINE_VERSION,
    protocolMajor: 2,
    abiMajor: 1,
    targets: ['win32-x64', 'linux-x64'],
  });
});

test('CLI verify succeeds for a complete platform artifact set', async t => {
  const root = await makeRoot(t);
  await writeLock(root);
  const result = cli('verify', '--root', root, '--target', 'win32-x64');
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stderr, '');
  assert.deepEqual(JSON.parse(result.stdout), {
    ok: true,
    command: 'verify',
    root: resolve(root),
    target: 'win32-x64',
    schemaVersion: 2,
    engineVersion: ENGINE_VERSION,
    protocolMajor: 2,
    abiMajor: 1,
    files: 2,
  });
});

test('CLI verify exits non-zero with actionable output for a bad hash', async t => {
  const tampered = Buffer.from(ENGINE);
  tampered[0] ^= 0x20;
  const root = await makeRoot(t, {...ARTIFACT_FILES, 'captraw-engine.exe': tampered});
  await writeLock(root);
  const result = cli('verify', '--root', root, '--target', 'win32-x64');
  assert.equal(result.status, 1);
  assert.equal(result.stdout, '');
  assert.match(result.stderr, /^captraw-lock: /);
  assert.match(result.stderr, /captraw-engine\.exe/);
  assert.match(result.stderr, /SHA-256 mismatch/);
  assert.doesNotMatch(result.stderr, /byte size mismatch/);
});

test('CLI verify exits non-zero for an artifact byte size mismatch', async t => {
  const tampered = Buffer.concat([ENGINE, Buffer.from('!')]);
  const root = await makeRoot(t, {...ARTIFACT_FILES, 'captraw-engine.exe': tampered});
  await writeLock(root);
  const result = cli('verify', '--root', root, '--target', 'win32-x64');
  assert.equal(result.status, 1);
  assert.equal(result.stdout, '');
  assert.match(result.stderr, /^captraw-lock: /);
  assert.match(result.stderr, /byte size mismatch/);
  assert.match(result.stderr, new RegExp(`expected ${ENGINE.length} bytes, got ${tampered.length} bytes`));
});

test('CLI rejects legacy schemaVersion 1 locks on validate and verify', async t => {
  const root = await makeRoot(t);
  await writeLock(root, v1Lock());
  for (const args of [['validate', '--root', root], ['verify', '--root', root, '--target', 'win32-x64']]) {
    const result = cli(...args);
    assert.equal(result.status, 1, result.stderr);
    assert.equal(result.stdout, '');
    assert.match(result.stderr, /^captraw-lock: /);
    assert.match(result.stderr, /schemaVersion 1 is no longer supported/);
    assert.match(result.stderr, /schemaVersion 2/);
  }
});

test('CLI verify exits non-zero for a missing platform target', async t => {
  const root = await makeRoot(t);
  await writeLock(root);
  const result = cli('verify', '--root', root, '--target', 'darwin-arm64');
  assert.equal(result.status, 1);
  assert.equal(result.stdout, '');
  assert.match(result.stderr, /^captraw-lock: /);
  assert.match(result.stderr, /target "darwin-arm64" is not listed in artifacts/);
  assert.match(result.stderr, /win32-x64/);
});

test('CLI validate exits non-zero for an invalid commit', async t => {
  const root = await makeRoot(t, {});
  const lock = validLock();
  lock.repositories.core.commit = CORE_COMMIT.toUpperCase();
  await writeLock(root, lock);
  const result = cli('validate', '--root', root);
  assert.equal(result.status, 1);
  assert.equal(result.stdout, '');
  assert.match(result.stderr, /^captraw-lock: /);
  assert.match(result.stderr, /repositories\.core\.commit must be a 40-character lowercase hexadecimal commit/);
});

test('CLI reports usage errors with exit code 2', async t => {
  const root = await makeRoot(t, {});
  const cases = [
    [],
    ['bogus'],
    ['verify', '--root', root],
    ['validate', '--root', root, '--target', 'win32-x64'],
    ['verify', '--root', root, '--target', 'win32-x64', '--bogus'],
  ];
  for (const args of cases) {
    const result = cli(...args);
    assert.equal(result.status, 2, `args: ${args.join(' ')}`);
    assert.equal(result.stdout, '');
    assert.match(result.stderr, /Usage:/);
  }
});
