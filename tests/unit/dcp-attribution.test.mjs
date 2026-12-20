// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// Validates the metadata-only DCP attribution manifest. When an extracted
// fixed ART tree is available, it also verifies every listed file hash.
import test from 'node:test';
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {existsSync, readFileSync} from 'node:fs';
import {join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';

const repoRoot = resolve(fileURLToPath(new URL('../..', import.meta.url)));
const manifest = JSON.parse(readFileSync(join(repoRoot, 'docs/DCP-ATTRIBUTION.json'), 'utf8'));
const policyCodes = {AllowCopying: 0, EmbedIfUsed: 1, NeverEmbed: 2, NoRestrictions: 3};

test('DCP attribution manifest pins upstream and records 160 profiles', () => {
  assert.equal(manifest.schemaVersion, 1);
  assert.equal(manifest.generator, 'lib/tools/dcp_attribution.cpp');
  assert.deepEqual(manifest.upstream, {
    project: 'ART',
    repository: 'https://github.com/artraweditor/ART',
    commit: '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b',
    tarballUrl: 'https://codeload.github.com/artraweditor/ART/tar.gz/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b',
    tarballSha256: 'cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855',
    license: 'GPL-3.0-or-later',
    dcpDirectory: 'data/dcpprofiles',
  });
  assert.equal(manifest.profileCount, 160);
  assert.equal(manifest.profiles.length, 160);
  assert.equal(new Set(manifest.profiles.map((p) => p.path)).size, 160);
});

test('every DCP attribution row has valid metadata and policy mapping', () => {
  const paths = manifest.profiles.map((p) => p.path);
  assert.deepEqual(paths, [...paths].sort());
  for (const row of manifest.profiles) {
    assert.match(row.path, /^data\/dcpprofiles\/.+\.dcp$/);
    assert.match(row.sha256, /^[0-9a-f]{64}$/);
    assert.equal(typeof row.profileName, 'string');
    assert.equal(row.profileName.length > 0, true);
    assert.equal(typeof row.uniqueCameraModel, 'string');
    assert.equal(row.uniqueCameraModel.length > 0, true);
    assert.equal(row.profileCopyright === null || (typeof row.profileCopyright === 'string' && row.profileCopyright.length > 0), true);
    assert.equal(Object.hasOwn(policyCodes, row.profileEmbedPolicy), true);
    assert.equal(row.profileEmbedPolicyCode, policyCodes[row.profileEmbedPolicy]);
  }
  assert.equal(manifest.profiles.filter((p) => p.profileCopyright !== null).length, 126);
  const policyCounts = {};
  for (const row of manifest.profiles) policyCounts[row.profileEmbedPolicy] = (policyCounts[row.profileEmbedPolicy] ?? 0) + 1;
  assert.deepEqual(policyCounts, {AllowCopying: 34, NoRestrictions: 126});
});

test('DCP hashes match extracted fixed ART tree when present', (t) => {
  const root = process.env.CAPTRAW_ART_UPSTREAM_ROOT
    ?? join(process.env.TEMP ?? '/tmp', 'captraw-art-r49', `ART-${manifest.upstream.commit}`);
  if (!existsSync(join(root, 'data', 'dcpprofiles'))) {
    t.skip(`extracted fixed ART tree not available at ${root}; set CAPTRAW_ART_UPSTREAM_ROOT to verify DCP hashes`);
    return;
  }
  for (const row of manifest.profiles) {
    const digest = createHash('sha256').update(readFileSync(join(root, ...row.path.split('/')))).digest('hex');
    assert.equal(digest, row.sha256, row.path);
  }
});
