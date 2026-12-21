// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {spawnSync} from 'node:child_process';
import {mkdtemp, mkdir, readFile, readdir, realpath, rm, symlink, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join, resolve, dirname} from 'node:path';
import {fileURLToPath} from 'node:url';
import {fetchNative, defaultTarget} from '../../scripts/fetch-native.mjs';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const sha = value => createHash('sha256').update(value).digest('hex');

async function fixture(t, specs) {
  const root = await mkdtemp(join(tmpdir(), 'captraw-fetch-native-'));
  t.after(() => rm(root, {recursive: true, force: true}));
  const target = defaultTarget();
  const files = specs.map(spec => {
    const bytes = spec.body === undefined ? Buffer.from('') : Buffer.from(spec.body);
    return {
      path: spec.path, url: spec.url || `https://example.invalid/${spec.path}`,
      bytes: spec.bytes ?? bytes.length, sha256: spec.sha256 ?? sha(bytes),
    };
  });
  const lockDir = join(root, 'repo');
  await mkdir(lockDir, {recursive: true});
  const lock = {
    schemaVersion: 2, engineVersion: 'CaptRAW-32_ART-1.26.10_LibRaw-3b20539',
    protocolMajor: 2, abiMajor: 1,
    repositories: {
      core: {url: 'https://github.com/He0xD4C0/captraw-core.git', commit: 'a'.repeat(40)},
      libs: {url: 'https://github.com/He0xD4C0/captraw-libs.git', commit: 'b'.repeat(40)},
    },
    upstream: {art: {url: 'https://github.com/artraweditor/ART', commit: '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b'}},
    artifacts: {[target]: {files}},
    noticesSha256: 'c'.repeat(64),
  };
  await writeFile(join(lockDir, 'captraw.lock.json'), JSON.stringify(lock));
  return {root: lockDir, target, files, cacheDir: join(root, 'cache'), outDir: join(root, 'out'),
    bytesFor: spec => Buffer.from(spec?.body ?? '')};
}

function body(spec) {
  return spec.body === undefined ? Buffer.from('') : Buffer.from(spec.body);
}

function responseFor(spec, headers = {}) {
  const bytes = body(spec);
  return new Response(bytes, {status: 200, headers: {'content-length': String(bytes.length), ...headers}});
}

test('fetchNative downloads, verifies, installs and reuses offline cache', async t => {
  const specs = [
    {path: 'captraw-engine.exe', body: 'engine-binary'},
    {path: 'licenses/notice.txt', body: ''},
  ];
  const f = await fixture(t, specs);
  const calls = [];
  const byUrl = new Map(f.files.map((entry, index) => [entry.url, specs[index]]));
  const fetchImpl = async (url, init) => {
    calls.push({url, init});
    return responseFor(byUrl.get(url));
  };
  const logs = [];
  const first = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl, log: line => logs.push(line)});
  assert.equal(first.schemaVersion, 2);
  assert.equal(first.files.length, 2);
  assert.equal(calls.length, 2);
  assert.equal(calls[0].init.redirect, 'manual');
  assert.equal(calls[0].init.headers['accept-encoding'], 'identity');
  assert.equal(first.files.every(file => file.cached === false), true);
  for (const spec of specs) {
    const bytes = body(spec);
    assert.deepEqual(await readFile(join(f.outDir, spec.path)), bytes);
    assert.deepEqual(await readFile(join(f.cacheDir, sha(bytes))), bytes);
  }
  assert.equal(logs.some(line => line.includes('download')), true);
  await rm(f.outDir, {recursive: true, force: true});
  const noFetch = async () => { throw new Error('network must not be used'); };
  const second = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl: noFetch, offline: true, log: () => {}});
  assert.equal(second.files.every(file => file.cached), true);
  assert.deepEqual(await readFile(join(f.outDir, 'captraw-engine.exe')), Buffer.from('engine-binary'));
  assert.deepEqual(await readFile(join(f.outDir, 'licenses/notice.txt')), Buffer.alloc(0));
});

test('digest, byte length and overlong stream failures clean temporary files', async t => {
  const cases = [
    {
      name: 'sha mismatch',
      specs: [{path: 'a.bin', body: 'payload', sha256: 'd'.repeat(64)}],
      make: spec => responseFor(spec),
      match: /SHA-256 mismatch/,
    },
    {
      name: 'content-length mismatch',
      specs: [{path: 'a.bin', body: 'payload'}],
      make: spec => new Response(body(spec), {status: 200, headers: {'content-length': '1'}}),
      match: /content-length/,
    },
    {
      name: 'short stream',
      specs: [{path: 'a.bin', body: 'payload'}, {path: 'b.bin', body: ''}].slice(0, 1).map(spec => ({
        ...spec, bytes: spec.body.length + 2, sha256: sha(Buffer.from('other')),
      })),
      make: spec => new Response(new ReadableStream({
        start(controller) { controller.enqueue(new TextEncoder().encode(spec.body)); controller.close(); },
      })),
      match: /byte size/,
    },
    {
      name: 'overlong stream',
      specs: [{path: 'a.bin', body: 'payload'}],
      make: spec => new Response(new ReadableStream({
        start(controller) {
          controller.enqueue(new TextEncoder().encode(spec.body + 'extra'));
          controller.close();
        },
      })),
      match: /exceeds pinned/,
    },
  ];
  for (const item of cases) {
    await t.test(item.name, async st => {
      const f = await fixture(st, item.specs);
      await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
        outDir: f.outDir, fetchImpl: async () => item.make(item.specs[0]), log: () => {}}), item.match);
      await assert.rejects(readFile(join(f.outDir, item.specs[0].path)));
      let cacheEntries = [];
      try { cacheEntries = await readdir(f.cacheDir); } catch {}
      assert.deepEqual(cacheEntries.filter(name => name.includes('.tmp-') || name.includes('staging')), []);
      const outEntries = await readdir(f.root);
      assert.equal(outEntries.includes('out'), false);
    });
  }
});

test('rejects non-identity content-encoding and HTTP errors', async t => {
  const spec = {path: 'a.bin', body: 'payload'};
  const f = await fixture(t, [spec]);
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async () => responseFor(spec, {'content-encoding': 'gzip'})}),
  /content-encoding/);
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async () => new Response('no', {status: 403})}), /HTTP 403/);
});

test('manual redirects allow HTTPS hops and reject downgrade, credentials, loops', async t => {
  const spec = {path: 'a.bin', body: 'redirected'};
  const f = await fixture(t, [spec]);
  const initialUrl = f.files[0].url;
  const calls = [];
  const ok = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async url => {
      calls.push(url);
      if (url === initialUrl) return new Response(null, {status: 302,
        headers: {location: 'https://cdn.example.invalid/native/a.bin?sig=1'}});
      return responseFor(spec);
    }});
  assert.equal(calls.length, 2);
  assert.equal(calls[1], 'https://cdn.example.invalid/native/a.bin?sig=1');
  assert.deepEqual(await readFile(join(f.outDir, 'a.bin')), Buffer.from('redirected'));
  assert.equal(ok.files[0].bytes, 10);
  let badIndex = 0;
  for (const [location, pattern] of [
    ['http://insecure.example.invalid/a', /absolute https/],
    ['https://user:secret@example.invalid/a', /without credentials/],
  ]) {
    await assert.rejects(fetchNative({root: f.root, target: f.target,
      cacheDir: join(f.cacheDir, `bad-${badIndex}`),
      outDir: join(f.outDir, `bad-${badIndex}`), log: () => {}, fetchImpl: async () =>
        new Response(null, {status: 307, headers: {location}}) }), pattern);
    ++badIndex;
  }
  await assert.rejects(fetchNative({root: f.root, target: f.target,
    cacheDir: join(f.cacheDir, 'loop'), outDir: join(f.outDir, 'loop'),
    log: () => {}, fetchImpl: async url =>
      new Response(null, {status: 301, headers: {location: url}}) }), /too many artifact redirects/);
});

test('tampered cache requires online refetch and offline fails without install', async t => {
  const spec = {path: 'tool.exe', body: 'trusted-bytes'};
  const f = await fixture(t, [spec]);
  let downloads = 0;
  const fetchImpl = async () => { ++downloads; return responseFor(spec); };
  await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl, log: () => {}});
  const cachePath = join(f.cacheDir, sha(body(spec)));
  await writeFile(cachePath, 'tampered');
  await rm(f.outDir, {recursive: true, force: true});
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, offline: true, log: () => {}, fetchImpl}), /offline mode/);
  await assert.rejects(readFile(join(f.outDir, spec.path)));
  await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl, log: () => {}});
  assert.equal(downloads, 2);
  assert.deepEqual(await readFile(cachePath), Buffer.from('trusted-bytes'));
});

test('install failure restores previous files and leaves no staging directory', async t => {
  const specs = [{path: 'keep.bin', body: 'new'}, {path: 'blocked.bin', body: 'never'}];
  const f = await fixture(t, specs);
  await mkdir(join(f.outDir, 'blocked.bin'), {recursive: true});
  await mkdir(join(f.outDir, 'keep.bin'), {recursive: true});
  await rm(join(f.outDir, 'keep.bin'), {recursive: true});
  await writeFile(join(f.outDir, 'keep.bin'), 'old');
  await mkdir(join(f.outDir, 'nested'), {recursive: true});
  await writeFile(join(f.outDir, 'nested/unrelated'), 'untouched');
  const byUrl = new Map(f.files.map((entry, index) => [entry.url, specs[index]]));
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async url =>
      responseFor(byUrl.get(url))}), /not a regular file/);
  assert.equal(await readFile(join(f.outDir, 'keep.bin'), 'utf8'), 'old');
  assert.equal(await readFile(join(f.outDir, 'nested/unrelated'), 'utf8'), 'untouched');
  const entries = await readdir(f.outDir);
  assert.deepEqual(entries.filter(name => name.startsWith('.captraw-staging-')), []);
  assert.equal(entries.includes('blocked.bin'), true);
});

test('rejects symlinked install destination without touching outside file', async t => {
  const outside = await mkdtemp(join(tmpdir(), 'captraw-fetch-outside-'));
  t.after(() => rm(outside, {recursive: true, force: true}));
  const spec = {path: 'link.bin', body: 'incoming'};
  const f = await fixture(t, [spec]);
  await mkdir(f.outDir, {recursive: true});
  const target = join(outside, 'outside.bin');
  await writeFile(target, 'outside');
  try { await symlink(target, join(f.outDir, 'link.bin'), 'file'); }
  catch (error) {
    if (['EPERM', 'EACCES', 'ENOTSUP'].includes(error.code)) { t.skip('symlink unavailable'); return; }
    throw error;
  }
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async () => responseFor(spec)}),
  /not a regular file/);
  assert.equal(await readFile(target, 'utf8'), 'outside');
});

test('missing target/invalid lock fail before any fetch; CLI reports usage status', async t => {
  const spec = {path: 'a.bin', body: 'a'};
  const f = await fixture(t, [spec]);
  let calls = 0;
  await assert.rejects(fetchNative({root: f.root, target: 'darwin-arm64', cacheDir: f.cacheDir,
    outDir: f.outDir, log: () => {}, fetchImpl: async () => { ++calls; return responseFor(spec); }}),
  /not listed in artifacts/);
  assert.equal(calls, 0);
  await writeFile(join(f.root, 'captraw.lock.json'), '{not json');
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl: async () => { ++calls; return responseFor(spec); }}), /not valid JSON/);
  assert.equal(calls, 0);
  const script = join(repoRoot, 'scripts/fetch-native.mjs');
  const help = spawnSync(process.execPath, [script, '--help'], {encoding: 'utf8'});
  assert.equal(help.status, 0);
  assert.match(help.stdout, /Usage:/);
  const bad = spawnSync(process.execPath, [script, '--unknown'], {encoding: 'utf8'});
  assert.equal(bad.status, 2);
  assert.match(bad.stderr, /Usage:/);
  const missing = spawnSync(process.execPath, [script, '--root', f.root], {encoding: 'utf8'});
  assert.equal(missing.status, 1);
  assert.match(missing.stderr, /fetch-native:/);
});

test('withModelPacks fetches, caches and offline-installs lock model packs', async t => {
  const nativeSpec = {path: 'engine.bin', body: 'native'};
  const f = await fixture(t, [nativeSpec]);
  const modelSpec = {body: 'model-pack-bytes'};
  const modelUrl = 'https://example.invalid/segmentation-small.tar.zst';
  const lockPath = join(f.root, 'captraw.lock.json');
  const lock = JSON.parse(await readFile(lockPath, 'utf8'));
  lock.modelPacks = [{id: 'segmentation-small', url: modelUrl,
    bytes: modelSpec.body.length, sha256: sha(Buffer.from(modelSpec.body))}];
  await writeFile(lockPath, JSON.stringify(lock));
  const nativeByUrl = new Map(f.files.map((entry, index) => [entry.url, [nativeSpec][index]]));
  const fetchImpl = async url => {
    if (url === modelUrl) return responseFor(modelSpec);
    return responseFor(nativeByUrl.get(url));
  };
  const first = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl, withModelPacks: true, log: () => {}});
  assert.equal(first.modelPacks.length, 1);
  assert.equal(first.modelPacks[0].id, 'segmentation-small');
  assert.equal(first.modelPacks[0].cached, false);
  const modelFile = join(f.outDir, 'models', `${lock.modelPacks[0].sha256}.bin`);
  assert.equal(first.modelPacks[0].installedPath, await realpath(modelFile));
  assert.deepEqual(await readFile(modelFile), Buffer.from(modelSpec.body));
  await rm(f.outDir, {recursive: true, force: true});
  const cached = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, offline: true, withModelPacks: true, log: () => {},
    fetchImpl: async () => { throw new Error('network must not be used'); }});
  assert.equal(cached.files.every(file => file.cached), true);
  assert.equal(cached.modelPacks[0].cached, true);
  assert.deepEqual(await readFile(modelFile), Buffer.from(modelSpec.body));
  // Without the opt-in flag the model URL is never fetched or installed.
  const noModelOut = join(f.root, 'no-model-out');
  const calls = [];
  await fetchNative({root: f.root, target: f.target, cacheDir: join(f.root, 'fresh-cache'),
    outDir: noModelOut, log: () => {}, fetchImpl: async (url, init) => {
      calls.push(url);
      return fetchImpl(url, init);
    }});
  assert.deepEqual(calls, f.files.map(entry => entry.url));
  await assert.rejects(readFile(join(noModelOut, 'models', `${lock.modelPacks[0].sha256}.bin`)));
});

test('model pack digest mismatch rejects transaction without installing natives', async t => {
  const nativeSpec = {path: 'engine.bin', body: 'native'};
  const f = await fixture(t, [nativeSpec]);
  const modelUrl = 'https://example.invalid/bad-model.tar.zst';
  const lockPath = join(f.root, 'captraw.lock.json');
  const lock = JSON.parse(await readFile(lockPath, 'utf8'));
  lock.modelPacks = [{id: 'bad-model', url: modelUrl, bytes: 5, sha256: 'f'.repeat(64)}];
  await writeFile(lockPath, JSON.stringify(lock));
  const fetchImpl = async url => url === modelUrl ? responseFor({body: 'bytes'})
    : responseFor(nativeSpec);
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, fetchImpl, withModelPacks: true, log: () => {}}), /SHA-256 mismatch/);
  await assert.rejects(readFile(join(f.outDir, nativeSpec.path)));
  await assert.rejects(readFile(join(f.outDir, 'models', `${'f'.repeat(64)}.bin`)));
});

test('noticesPath verifies lock noticesSha256 before any install', async t => {
  const nativeSpec = {path: 'engine.bin', body: 'native'};
  const f = await fixture(t, [nativeSpec]);
  const notices = Buffer.from('third-party notices manifest\n');
  const noticesFile = join(f.root, 'NOTICES.txt');
  await writeFile(noticesFile, notices);
  const lockPath = join(f.root, 'captraw.lock.json');
  const lock = JSON.parse(await readFile(lockPath, 'utf8'));
  lock.noticesSha256 = sha(notices);
  await writeFile(lockPath, JSON.stringify(lock));
  const ok = await fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: f.outDir, noticesPath: noticesFile, log: () => {},
    fetchImpl: async () => responseFor(nativeSpec)});
  assert.equal(ok.noticesVerified, true);
  assert.deepEqual(await readFile(join(f.outDir, nativeSpec.path)), Buffer.from('native'));
  await writeFile(noticesFile, Buffer.from('tampered notices\n'));
  const otherOut = join(f.root, 'other-out');
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: otherOut, noticesPath: noticesFile, log: () => {},
    fetchImpl: async () => { throw new Error('must not fetch'); }}), /notices SHA-256 mismatch/);
  await assert.rejects(readFile(join(otherOut, nativeSpec.path)));
  await assert.rejects(fetchNative({root: f.root, target: f.target, cacheDir: f.cacheDir,
    outDir: otherOut, noticesPath: join(f.root, 'missing-notices'), log: () => {},
    fetchImpl: async () => { throw new Error('must not fetch'); }}), /cannot read notices file/);
});
