// SPDX-License-Identifier: GPL-3.0-or-later
import test from 'node:test';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {existsSync} from 'node:fs';
import {mkdir, mkdtemp, readFile, rm, symlink, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {dirname, join, resolve} from 'node:path';
import {
  DEFAULT_MANIFEST_PATH, HEADER_BYTES, PROVENANCE_PHRASES, REPO_ROOT, SCHEMA_VERSION,
  SOURCE_EXTENSIONS, UPSTREAM, auditImports, validateImports, validateManifest,
} from '../../scripts/art-imports.mjs';

const SCRIPT = resolve(import.meta.dirname, '../../scripts/art-imports.mjs');
const COMMIT = UPSTREAM.commit;
const LINK_UNSUPPORTED = new Set(['EPERM', 'EACCES', 'ENOSYS', 'EINVAL', 'ENOTSUP', 'UNKNOWN']);
const sha256 = bytes => createHash('sha256').update(bytes).digest('hex');
const runCli = (...args) => spawnSync(process.execPath, [SCRIPT, ...args], {encoding: 'utf8'});

const UPSTREAM_CPP = Buffer.from('// upstream fixture src/engine/dcp.cc\nint upstream_dcp() { return 1; }\n');
const UPSTREAM_H = Buffer.from('// upstream fixture src/engine/dcp.h\nstruct UpstreamDcp {};\n');
const HEADER = [
  '// SPDX-License-Identifier: GPL-3.0-or-later',
  '// Copyright (c) 2012 Oliver Duis',
  '// Copyright (C) 2026 CaptRAW Contributors',
  `// Adapted from ART (artraweditor/ART) src/engine/dcp.cc at commit ${COMMIT}.`,
  '',
].join('\n');
const LOCAL_HPP = `${HEADER}// Rewritten header fixture.\n#pragma once\n`;
const LOCAL_CPP = `${HEADER}// Rewritten source fixture.\n`;

function validManifest() {
  return {
    schemaVersion: SCHEMA_VERSION,
    upstream: {...UPSTREAM},
    imports: [{
      id: 'dcp-metadata',
      date: '2026-12-20',
      license: 'GPL-3.0-or-later',
      upstreamCommit: COMMIT,
      localPaths: [
        'lib/include/captraw/dcp_metadata.hpp',
        'lib/src/dcp_metadata.cpp',
      ],
      upstreamPaths: [
        {path: 'src/engine/dcp.cc', sha256: sha256(UPSTREAM_CPP)},
        {path: 'src/engine/dcp.h', sha256: sha256(UPSTREAM_H)},
      ],
      adaptation: 'Reworked the upstream DCP metadata parser for fixture tests.',
    }],
  };
}

// Creates an isolated directory under the system temp directory and removes
// it when the test finishes, including on assertion failure.
async function makeTemp(t) {
  const base = await mkdtemp(join(tmpdir(), 'captraw-art-imports-'));
  t.after(() => rm(base, {recursive: true, force: true}));
  return base;
}

async function writeFiles(root, files) {
  for (const [path, content] of Object.entries(files)) {
    const file = join(root, ...path.split('/'));
    await mkdir(dirname(file), {recursive: true});
    await writeFile(file, content);
  }
}

async function makeFixture(t, options = {}) {
  const base = await makeTemp(t);
  const root = join(base, 'repo');
  const upstreamRoot = join(base, 'art');
  const manifest = options.manifest ?? validManifest();
  const localFiles = options.localFiles ?? {
    'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
    'lib/src/dcp_metadata.cpp': LOCAL_CPP,
  };
  const upstreamFiles = options.upstreamFiles ?? {
    'src/engine/dcp.cc': UPSTREAM_CPP,
    'src/engine/dcp.h': UPSTREAM_H,
  };
  await mkdir(join(root, 'docs'), {recursive: true});
  await mkdir(upstreamRoot, {recursive: true});
  await writeFiles(root, localFiles);
  await writeFiles(upstreamRoot, upstreamFiles);
  const manifestPath = join(root, 'docs', 'ART-IMPORTS.json');
  await writeFile(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`);
  return {base, root, upstreamRoot, manifestPath, manifest};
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

const errorsText = report => report.errors.join('\n');

test('valid manifest passes structural validation and full audit with upstream hashes', async t => {
  assert.equal(SCHEMA_VERSION, 1);
  assert.equal(UPSTREAM.repository, 'https://github.com/artraweditor/ART');
  assert.equal(UPSTREAM.commit, '1e0e12c62e4f329d30bb5624d62a23a663ffbe6b');
  assert.equal(UPSTREAM.tarballSha256, 'cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855');
  assert.match(UPSTREAM.tarballSha256, /^[0-9a-f]{64}$/);
  assert.ok(PROVENANCE_PHRASES.includes('Adapted from ART'));
  assert.ok(SOURCE_EXTENSIONS.has('.cpp'));
  assert.ok(SOURCE_EXTENSIONS.has('.hpp'));
  assert.ok(SOURCE_EXTENSIONS.has('.ts'));
  assert.ok(SOURCE_EXTENSIONS.has('.tsx'));

  const manifest = validManifest();
  assert.equal(validateManifest(manifest), manifest);

  const {root, upstreamRoot, manifestPath} = await makeFixture(t, {manifest});
  const report = await validateImports({manifestPath, root, upstreamRoot});
  assert.equal(report.ok, true);
  assert.deepEqual(report.errors, []);
  assert.equal(report.manifest, resolve(manifestPath));
  assert.equal(report.root, resolve(root));
  assert.equal(report.upstreamRoot, resolve(upstreamRoot));
  assert.equal(report.schemaVersion, 1);
  assert.equal(report.imports, 1);
  assert.equal(report.localFiles, 2);
  assert.equal(report.upstreamFiles, 2);
  assert.equal(report.upstreamChecked, true);

  const audited = await auditImports({manifestPath, root, upstreamRoot});
  assert.deepEqual(audited, report);
});

test('non-source local files only need to exist, without a provenance header', async t => {
  const manifest = validManifest();
  manifest.imports[0].localPaths.push('lib/data/dcp-notes.txt');
  const {root, upstreamRoot, manifestPath} = await makeFixture(t, {
    manifest,
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': LOCAL_CPP,
      'lib/data/dcp-notes.txt': 'plain data file without comment header\n',
    },
  });
  const report = await auditImports({manifestPath, root, upstreamRoot});
  assert.equal(report.ok, true, errorsText(report));
  assert.equal(report.localFiles, 3);
});

test('accepts provenance markers in TypeScript sources and rejects markers beyond the header window', async t => {
  const manifest = validManifest();
  manifest.imports[0].localPaths.push('apps/desktop/src/imported.ts');
  const tsHeader = `// SPDX-License-Identifier: GPL-3.0-or-later\n// Ported from ART (artraweditor/ART) src/engine/dcp.cc at commit ${COMMIT}.\nexport const fixture = 1;\n`;
  const first = await makeFixture(t, {
    manifest,
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': LOCAL_CPP,
      'apps/desktop/src/imported.ts': tsHeader,
    },
  });
  const passing = await auditImports({manifestPath: first.manifestPath, root: first.root, upstreamRoot: first.upstreamRoot});
  assert.equal(passing.ok, true, errorsText(passing));

  // The marker must appear within the first HEADER_BYTES; text after that is body.
  const second = await makeFixture(t, {
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': `${' '.repeat(HEADER_BYTES)}${HEADER}`,
    },
  });
  const failing = await auditImports({manifestPath: second.manifestPath, root: second.root});
  assert.equal(failing.ok, false);
  assert.match(errorsText(failing), /local source file header is missing an "Adapted from ART" provenance marker and the fixed ART commit/);
});

test('rejects wrong fixed upstream pins and per-import upstream commits', () => {
  const cases = [
    [m => { m.upstream.project = 'darktable'; }, /upstream\.project must be the fixed ART project "ART"/],
    [m => { m.upstream.repository = 'https://example.invalid/ART'; }, /upstream\.repository must be the fixed ART repository URL/],
    [m => { m.upstream.commit = COMMIT.toUpperCase(); }, /upstream\.commit must be the fixed ART commit/],
    [m => { m.upstream.commit = 'f'.repeat(40); }, /upstream\.commit must be the fixed ART commit/],
    [m => { m.upstream.tarballSha256 = '0'.repeat(64); }, /upstream\.tarballSha256 must be the fixed ART tarball SHA-256/],
    [m => { m.upstream.tarballSha256 = 'abc'; }, /upstream\.tarballSha256 must be the fixed ART tarball SHA-256/],
    [m => { m.upstream.license = 'MIT'; }, /upstream\.license must be the fixed ART license "GPL-3\.0-or-later"/],
    [m => { m.imports[0].upstreamCommit = 'f'.repeat(40); }, /imports\[0\]\.upstreamCommit must be the fixed ART commit/],
    [m => { m.imports[0].upstreamCommit = COMMIT.toUpperCase(); }, /imports\[0\]\.upstreamCommit must be the fixed ART commit/],
  ];
  for (const [mutate, pattern] of cases) {
    const manifest = validManifest();
    mutate(manifest);
    assert.throws(() => validateManifest(manifest), pattern);
  }
});

test('rejects unknown fields, unsupported schema, and malformed manifest records', () => {
  assert.throws(() => validateManifest(null), /manifest must be a JSON object/);
  assert.throws(() => validateManifest([]), /manifest must be a JSON object/);
  const cases = [
    [m => { m.generatedAt = '2026-12-20'; }, /generatedAt is not a supported field/],
    [m => { m.schemaVersion = 2; }, /schemaVersion must be 1/],
    [m => { m.upstream.extra = true; }, /upstream\.extra is not a supported field/],
    [m => { delete m.upstream.repository; }, /upstream\.repository must be the fixed ART repository URL/],
    [m => { m.imports = {}; }, /imports must be a non-empty array/],
    [m => { m.imports = []; }, /imports must be a non-empty array/],
    [m => { m.imports[0] = 'dcp'; }, /imports\[0\] must be an object/],
    [m => { m.imports[0].extra = true; }, /imports\[0\]\.extra is not a supported field/],
    [m => { m.imports[0].id = 'Bad ID'; }, /imports\[0\]\.id must be a lowercase identifier/],
    [m => { m.imports[0].id = ''; }, /imports\[0\]\.id must be a lowercase identifier/],
    [m => {
      m.imports.push({...structuredClone(m.imports[0]), localPaths: ['lib/other.cpp']});
    }, /imports\[1\]\.id duplicates import id "dcp-metadata"/],
    [m => { m.imports[0].date = '2026-02-30'; }, /imports\[0\]\.date must be a real calendar date in YYYY-MM-DD format/],
    [m => { m.imports[0].date = '2026-13-01'; }, /date must be a real calendar date/],
    [m => { m.imports[0].date = '2026/12/20'; }, /date must be a real calendar date/],
    [m => { delete m.imports[0].date; }, /date must be a real calendar date/],
    [m => { m.imports[0].license = ''; }, /imports\[0\]\.license must be a non-empty SPDX license expression/],
    [m => { m.imports[0].license = ' GPL-3.0-or-later '; }, /imports\[0\]\.license must be a non-empty SPDX license expression/],
    [m => { m.imports[0].license = 'GPL-3.0-or-later; rm'; }, /imports\[0\]\.license must be a non-empty SPDX license expression/],
    [m => { m.imports[0].license = null; }, /imports\[0\]\.license must be a non-empty SPDX license expression/],
    [m => { m.imports[0].adaptation = '   '; }, /imports\[0\]\.adaptation must be a non-empty single-line summary/],
    [m => { m.imports[0].adaptation = 'line one\nline two'; }, /imports\[0\]\.adaptation must be a non-empty single-line summary/],
    [m => { m.imports[0].adaptation = 7; }, /imports\[0\]\.adaptation must be a non-empty single-line summary/],
    [m => { m.imports[0].localPaths = []; }, /imports\[0\]\.localPaths must be a non-empty array/],
    [m => { m.imports[0].upstreamPaths = []; }, /imports\[0\]\.upstreamPaths must be a non-empty array/],
    [m => { m.imports[0].upstreamPaths[0] = 'src/engine/dcp.cc'; }, /upstreamPaths\[0\] must be an object with path and sha256/],
    [m => { m.imports[0].upstreamPaths[0].extra = true; }, /upstreamPaths\[0\]\.extra is not a supported field/],
    [m => { m.imports[0].upstreamPaths[0].sha256 = sha256(UPSTREAM_CPP).toUpperCase(); }, /sha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
    [m => { m.imports[0].upstreamPaths[0].sha256 = 'abc'; }, /sha256 must be a 64-character lowercase hexadecimal SHA-256 digest/],
  ];
  for (const [mutate, pattern] of cases) {
    const manifest = validManifest();
    mutate(manifest);
    assert.throws(() => validateManifest(manifest), pattern);
  }
});

test('rejects duplicate and illegal local and upstream paths', () => {
  const cases = [
    [m => { m.imports[0].localPaths.push(m.imports[0].localPaths[0]); }, /localPaths\[2\] duplicates local path "lib\/include\/captraw\/dcp_metadata\.hpp"/],
    [m => {
      m.imports.push({
        ...structuredClone(m.imports[0]),
        id: 'second-import',
        localPaths: ['lib/include/captraw/dcp_metadata.hpp'],
        upstreamPaths: [{path: 'src/engine/other.cc', sha256: 'b'.repeat(64)}],
      });
    }, /localPaths\[0\] local path "lib\/include\/captraw\/dcp_metadata\.hpp" is already recorded by import "dcp-metadata"/],
    [m => { m.imports[0].upstreamPaths.push({...m.imports[0].upstreamPaths[0]}); }, /upstreamPaths\[2\]\.path duplicates upstream path "src\/engine\/dcp\.cc"/],
    [m => { m.imports[0].localPaths[0] = '/etc/passwd'; }, /localPaths\[0\] "\/etc\/passwd" must be a relative path/],
    [m => { m.imports[0].localPaths[0] = 'C:/lib/x.cpp'; }, /localPaths\[0\] "C:\/lib\/x\.cpp" must be a relative path/],
    [m => { m.imports[0].localPaths[0] = 'lib\\x.cpp'; }, /must use forward slashes/],
    [m => { m.imports[0].localPaths[0] = '../escape.cpp'; }, /must not contain empty, "\." or "\.\." path segments/],
    [m => { m.imports[0].localPaths[0] = 'lib/./x.cpp'; }, /must not contain empty, "\." or "\.\." path segments/],
    [m => { m.imports[0].localPaths[0] = 'lib//x.cpp'; }, /must not contain empty, "\." or "\.\." path segments/],
    [m => { m.imports[0].localPaths[0] = ''; }, /localPaths\[0\] must be a non-empty relative POSIX path/],
    [m => { m.imports[0].localPaths[0] = 'lib/x.cpp\n'; }, /must not contain control characters/],
    [m => { m.imports[0].localPaths[0] = 42; }, /localPaths\[0\] must be a non-empty relative POSIX path/],
    [m => { m.imports[0].upstreamPaths[0].path = '../upstream.cc'; }, /upstreamPaths\[0\]\.path "\.\.\/upstream\.cc" must not contain empty, "\." or "\.\." path segments/],
    [m => { m.imports[0].upstreamPaths[0].path = '/abs/upstream.cc'; }, /upstreamPaths\[0\]\.path "\/abs\/upstream\.cc" must be a relative path/],
    [m => { m.imports[0].upstreamPaths[0].path = 'src\\engine\\dcp.cc'; }, /must use forward slashes/],
  ];
  for (const [mutate, pattern] of cases) {
    const manifest = validManifest();
    mutate(manifest);
    assert.throws(() => validateManifest(manifest), pattern);
  }
});

test('auditImports reports missing manifest, malformed JSON, structural errors, and invalid roots', async t => {
  const {base, root, upstreamRoot, manifestPath} = await makeFixture(t);

  const missing = await auditImports({manifestPath: join(base, 'missing.json'), root});
  assert.equal(missing.ok, false);
  assert.deepEqual(missing.errors, [`manifest file does not exist: ${resolve(base, 'missing.json')}`]);
  await assert.rejects(validateImports({manifestPath: join(base, 'missing.json'), root}), /manifest file does not exist:/);

  const malformed = join(base, 'malformed.json');
  await writeFile(malformed, '{not json');
  const badJson = await auditImports({manifestPath: malformed, root});
  assert.equal(badJson.ok, false);
  assert.match(errorsText(badJson), /is not valid JSON/);
  assert.equal(badJson.imports, 0);

  const structurallyBad = join(base, 'bad-pin.json');
  await writeFile(structurallyBad, JSON.stringify({...validManifest(), upstream: {...UPSTREAM, commit: 'f'.repeat(40)}}));
  const badPin = await auditImports({manifestPath: structurallyBad, root});
  assert.equal(badPin.ok, false);
  assert.match(errorsText(badPin), /upstream\.commit must be the fixed ART commit/);

  const missingRoot = await auditImports({manifestPath, root: join(base, 'missing-root'), upstreamRoot});
  assert.equal(missingRoot.ok, false);
  assert.match(errorsText(missingRoot), /repo root directory does not exist:/);
  assert.equal(missingRoot.upstreamChecked, true);

  const rootFile = join(base, 'root-file.txt');
  await writeFile(rootFile, 'not a directory\n');
  const fileRoot = await auditImports({manifestPath, root: rootFile});
  assert.equal(fileRoot.ok, false);
  assert.match(errorsText(fileRoot), /repo root path is not a directory:/);
});

test('auditImports reports missing and non-regular local files', async t => {
  const missing = await makeFixture(t, {
    localFiles: {'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP},
  });
  const missingReport = await auditImports({manifestPath: missing.manifestPath, root: missing.root});
  assert.equal(missingReport.ok, false);
  assert.equal(missingReport.localFiles, 2);
  const missingMessage = `import "dcp-metadata" local file does not exist: lib/src/dcp_metadata.cpp (under ${resolve(missing.root)})`;
  assert.ok(missingReport.errors.includes(missingMessage), errorsText(missingReport));

  await assert.rejects(validateImports({manifestPath: missing.manifestPath, root: missing.root}), error => {
    assert.match(error.message, /local file does not exist: lib\/src\/dcp_metadata\.cpp/);
    assert.equal(error.report.ok, false);
    assert.ok(error.report.errors.includes(missingMessage));
    return true;
  });

  const directory = await makeFixture(t, {
    localFiles: {'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP},
  });
  await mkdir(join(directory.root, 'lib', 'src', 'dcp_metadata.cpp'), {recursive: true});
  const directoryReport = await auditImports({manifestPath: directory.manifestPath, root: directory.root});
  assert.equal(directoryReport.ok, false);
  assert.ok(directoryReport.errors.includes('import "dcp-metadata" local path is not a regular file: lib/src/dcp_metadata.cpp'), errorsText(directoryReport));
});

test('auditImports rejects symlinked local files and symlinked parent directories', async t => {
  const outside = await makeTemp(t);
  const outsideFile = join(outside, 'outside.cpp');
  const outsideDir = join(outside, 'outside-dir');
  await writeFile(outsideFile, LOCAL_CPP);
  await mkdir(outsideDir);
  await writeFile(join(outsideDir, 'dcp_metadata.cpp'), LOCAL_CPP);
  const {root, manifestPath} = await makeFixture(t, {
    localFiles: {'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP},
  });
  const linkPath = join(root, 'lib', 'src', 'dcp_metadata.cpp');
  await mkdir(dirname(linkPath), {recursive: true});

  let linkError = await createLinkOrNull(outsideFile, linkPath, 'file');
  if (linkError) linkError = await createLinkOrNull(outsideDir, linkPath, 'junction');
  if (linkError) {
    t.skip(`cannot create file or directory links on this host (${linkError.code})`);
    return;
  }
  const report = await auditImports({manifestPath, root});
  assert.equal(report.ok, false);
  assert.ok(report.errors.includes(`import "dcp-metadata" local path contains a symbolic link (not allowed) at "lib/src/dcp_metadata.cpp" under ${resolve(root)}`), errorsText(report));

  // A symlinked parent directory must be rejected before the regular file
  // behind it is opened, even when the final component itself is a file.
  const manifest = validManifest();
  manifest.imports[0].localPaths[1] = 'lib/linked/dcp_metadata.cpp';
  const nested = await makeFixture(t, {
    manifest,
    localFiles: {'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP},
  });
  const linkedDir = join(nested.root, 'lib', 'linked');
  const linkedDirError = await createLinkOrNull(outsideDir, linkedDir, 'junction');
  if (linkedDirError) {
    t.diagnostic(`cannot create directory links on this host (${linkedDirError.code})`);
    return;
  }
  const nestedReport = await auditImports({manifestPath: nested.manifestPath, root: nested.root});
  assert.equal(nestedReport.ok, false);
  assert.ok(nestedReport.errors.includes(`import "dcp-metadata" local path contains a symbolic link (not allowed) at "lib/linked" under ${resolve(nested.root)}`), errorsText(nestedReport));
});

test('auditImports requires ART provenance markers and the fixed commit in local source headers', async t => {
  const noProvenance = await makeFixture(t, {
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': '// Copied without provenance\nint rewritten() { return 0; }\n',
    },
  });
  const missingBoth = await auditImports({manifestPath: noProvenance.manifestPath, root: noProvenance.root});
  assert.equal(missingBoth.ok, false);
  assert.ok(missingBoth.errors.some(message => message.includes('local source file header is missing an "Adapted from ART" provenance marker and the fixed ART commit')
    && message.endsWith(': lib/src/dcp_metadata.cpp')), errorsText(missingBoth));

  const wrongCommit = await makeFixture(t, {
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': LOCAL_CPP.replace(COMMIT, 'f'.repeat(40)),
    },
  });
  const missingCommit = await auditImports({manifestPath: wrongCommit.manifestPath, root: wrongCommit.root});
  assert.equal(missingCommit.ok, false);
  assert.ok(missingCommit.errors.some(message => message.includes(`local source file header is missing the fixed ART commit ${COMMIT}: lib/src/dcp_metadata.cpp`)), errorsText(missingCommit));
  assert.ok(!missingCommit.errors.some(message => message.includes('provenance marker')), errorsText(missingCommit));

  const noMarker = await makeFixture(t, {
    localFiles: {
      'lib/include/captraw/dcp_metadata.hpp': LOCAL_HPP,
      'lib/src/dcp_metadata.cpp': `// SPDX-License-Identifier: GPL-3.0-or-later\n// at commit ${COMMIT}\nint rewritten() { return 0; }\n`,
    },
  });
  const missingMarker = await auditImports({manifestPath: noMarker.manifestPath, root: noMarker.root});
  assert.equal(missingMarker.ok, false);
  assert.ok(missingMarker.errors.some(message => message.includes('local source file header is missing an "Adapted from ART" provenance marker: lib/src/dcp_metadata.cpp')), errorsText(missingMarker));
  assert.ok(!missingMarker.errors.some(message => message.includes(`fixed ART commit ${COMMIT}`)), errorsText(missingMarker));
});

test('auditImports reports upstream SHA-256 mismatches for all listed files', async t => {
  const expectedCpp = sha256(UPSTREAM_CPP);
  const expectedH = sha256(UPSTREAM_H);
  const {root, upstreamRoot, manifestPath} = await makeFixture(t, {
    upstreamFiles: {
      'src/engine/dcp.cc': Buffer.from('tampered upstream dcp source\n'),
      'src/engine/dcp.h': Buffer.from('tampered upstream dcp header\n'),
    },
  });
  const report = await auditImports({manifestPath, root, upstreamRoot});
  assert.equal(report.ok, false);
  assert.equal(report.upstreamChecked, true);
  assert.equal(report.upstreamFiles, 2);
  assert.equal(report.errors.length, 2, errorsText(report));
  assert.ok(report.errors.some(message => message.includes(`upstream file "src/engine/dcp.cc" SHA-256 mismatch: manifest records ${expectedCpp}, actual is ${sha256('tampered upstream dcp source\n')}`)), errorsText(report));
  assert.ok(report.errors.some(message => message.includes(`upstream file "src/engine/dcp.h" SHA-256 mismatch: manifest records ${expectedH}, actual is ${sha256('tampered upstream dcp header\n')}`)), errorsText(report));

  await assert.rejects(validateImports({manifestPath, root, upstreamRoot}), error => {
    assert.match(error.message, /upstream file "src\/engine\/dcp\.cc" SHA-256 mismatch/);
    assert.equal(error.report.errors.length, 2);
    assert.equal(error.report.upstreamChecked, true);
    return true;
  });
});

test('auditImports reports missing, non-regular, and invalid upstream entries and roots', async t => {
  const {base, root, upstreamRoot, manifestPath} = await makeFixture(t, {
    upstreamFiles: {'src/engine/dcp.h': UPSTREAM_H},
  });
  const missingFile = await auditImports({manifestPath, root, upstreamRoot});
  assert.equal(missingFile.ok, false);
  assert.equal(missingFile.upstreamChecked, true);
  assert.ok(missingFile.errors.some(message => message.includes(`upstream file does not exist under ${resolve(upstreamRoot)}: "src/engine/dcp.cc"`)), errorsText(missingFile));

  await mkdir(join(upstreamRoot, 'src', 'engine', 'dcp.cc'), {recursive: true});
  const directoryEntry = await auditImports({manifestPath, root, upstreamRoot});
  assert.equal(directoryEntry.ok, false);
  assert.ok(directoryEntry.errors.some(message => message.includes(`upstream path is not a regular file: "src/engine/dcp.cc" under ${resolve(upstreamRoot)}`)), errorsText(directoryEntry));

  const missingRoot = await auditImports({manifestPath, root, upstreamRoot: join(base, 'missing-art')});
  assert.equal(missingRoot.ok, false);
  assert.equal(missingRoot.upstreamChecked, false);
  assert.ok(missingRoot.errors.some(message => message.includes(`upstream root directory does not exist: ${resolve(base, 'missing-art')}`)), errorsText(missingRoot));

  const rootFile = join(base, 'art-file.txt');
  await writeFile(rootFile, 'not a directory\n');
  const fileRoot = await auditImports({manifestPath, root, upstreamRoot: rootFile});
  assert.equal(fileRoot.ok, false);
  assert.equal(fileRoot.upstreamChecked, false);
  assert.ok(fileRoot.errors.some(message => message.includes(`upstream root path is not a directory: ${resolve(rootFile)}`)), errorsText(fileRoot));
});

test('auditImports rejects symlinked upstream paths', async t => {
  const outside = await makeTemp(t);
  const outsideFile = join(outside, 'outside-dcp.cc');
  const outsideDir = join(outside, 'outside-dir');
  await writeFile(outsideFile, UPSTREAM_CPP);
  await mkdir(outsideDir);
  const {root, upstreamRoot, manifestPath} = await makeFixture(t, {
    upstreamFiles: {'src/engine/dcp.h': UPSTREAM_H},
  });
  const linkPath = join(upstreamRoot, 'src', 'engine', 'dcp.cc');

  let linkError = await createLinkOrNull(outsideFile, linkPath, 'file');
  if (linkError) linkError = await createLinkOrNull(outsideDir, linkPath, 'junction');
  if (linkError) {
    t.skip(`cannot create file or directory links on this host (${linkError.code})`);
    return;
  }
  const report = await auditImports({manifestPath, root, upstreamRoot});
  assert.equal(report.ok, false);
  assert.equal(report.upstreamChecked, true);
  assert.ok(report.errors.some(message => message.includes(`upstream path contains a symbolic link (not allowed) at "src/engine/dcp.cc" under ${resolve(upstreamRoot)}`)), errorsText(report));
});

test('CLI validate exits 0 with human and JSON output, with or without upstream root', async t => {
  const {root, upstreamRoot, manifestPath} = await makeFixture(t);
  const human = runCli('validate', '--manifest', manifestPath, '--root', root, '--upstream-root', upstreamRoot);
  assert.equal(human.status, 0, human.stderr);
  assert.equal(human.stderr, '');
  assert.match(human.stdout, /art-imports: manifest valid: /);
  assert.match(human.stdout, /art-imports: imports=1 localFiles=2 upstreamFiles=2/);
  assert.match(human.stdout, new RegExp(`art-imports: upstream hashes verified \\(2 files\\) under `));

  const json = runCli('validate', '--manifest', manifestPath, '--root', root, '--upstream-root', upstreamRoot, '--json');
  assert.equal(json.status, 0, json.stderr);
  assert.equal(json.stderr, '');
  assert.deepEqual(JSON.parse(json.stdout), {
    ok: true,
    manifest: resolve(manifestPath),
    root: resolve(root),
    upstreamRoot: resolve(upstreamRoot),
    schemaVersion: 1,
    imports: 1,
    localFiles: 2,
    upstreamFiles: 2,
    upstreamChecked: true,
    errors: [],
  });

  const noUpstream = runCli('validate', '--manifest', manifestPath, '--root', root);
  assert.equal(noUpstream.status, 0, noUpstream.stderr);
  assert.match(noUpstream.stdout, /upstream hashes not checked \(pass --upstream-root to verify\)/);
  assert.doesNotMatch(noUpstream.stdout, /upstream hashes verified/);
});

test('CLI validate failures exit 1, report every error, and keep --json stdout parseable', async t => {
  const {base, root, upstreamRoot, manifestPath} = await makeFixture(t);
  await writeFile(join(upstreamRoot, 'src/engine/dcp.cc'), 'tampered upstream\n');
  const tamperedActual = sha256('tampered upstream\n');

  const human = runCli('validate', '--manifest', manifestPath, '--root', root, '--upstream-root', upstreamRoot);
  assert.equal(human.status, 1);
  assert.equal(human.stdout, '');
  assert.match(human.stderr, /^art-imports: import "dcp-metadata" upstream file "src\/engine\/dcp\.cc" SHA-256 mismatch: manifest records [0-9a-f]{64}, actual is [0-9a-f]{64}/);
  assert.ok(human.stderr.includes(tamperedActual), human.stderr);

  const json = runCli('validate', '--manifest', manifestPath, '--root', root, '--upstream-root', upstreamRoot, '--json');
  assert.equal(json.status, 1);
  assert.equal(json.stderr, '');
  const report = JSON.parse(json.stdout);
  assert.equal(report.ok, false);
  assert.equal(report.upstreamChecked, true);
  assert.equal(report.errors.length, 1);
  assert.match(report.errors[0], /upstream file "src\/engine\/dcp\.cc" SHA-256 mismatch/);
  assert.ok(report.errors[0].includes(tamperedActual));

  const missing = runCli('validate', '--manifest', join(base, 'missing.json'), '--root', root, '--json');
  assert.equal(missing.status, 1);
  assert.equal(missing.stderr, '');
  const missingReport = JSON.parse(missing.stdout);
  assert.equal(missingReport.ok, false);
  assert.deepEqual(missingReport.errors, [`manifest file does not exist: ${resolve(base, 'missing.json')}`]);

  const malformedPath = join(base, 'malformed.json');
  await writeFile(malformedPath, '{not json');
  const malformed = runCli('validate', '--manifest', malformedPath, '--root', root);
  assert.equal(malformed.status, 1);
  assert.equal(malformed.stdout, '');
  assert.match(malformed.stderr, /^art-imports: manifest .*malformed\.json is not valid JSON:/);
});

test('CLI usage errors exit 2 with usage text and --help exits 0', async () => {
  const cases = [
    [[], /expected exactly one command: validate/],
    [['frobnicate'], /expected exactly one command: validate/],
    [['validate', 'extra'], /expected exactly one command: validate/],
    [['validate', '--bogus'], /Unknown option '--bogus'/],
    [['validate', '--manifest'], /Option '--manifest <value>' argument missing/],
    [['validate', '--upstream-root'], /Option '--upstream-root <value>' argument missing/],
  ];
  for (const [args, pattern] of cases) {
    const result = runCli(...args);
    assert.equal(result.status, 2, `${args.join(' ')}\n${result.stderr}`);
    assert.equal(result.stdout, '');
    assert.match(result.stderr, pattern);
    assert.match(result.stderr, /Usage:/);
  }
  const help = runCli('--help');
  assert.equal(help.status, 0);
  assert.equal(help.stderr, '');
  assert.match(help.stdout, /^Usage:/);
  const shortHelp = runCli('-h');
  assert.equal(shortHelp.status, 0);
  assert.match(shortHelp.stdout, /^Usage:/);
});

test('repository docs/ART-IMPORTS.json validates locally and against the extracted fixed ART tree when present', async t => {
  assert.ok(existsSync(DEFAULT_MANIFEST_PATH), `missing ${DEFAULT_MANIFEST_PATH}`);
  const manifest = JSON.parse(await readFile(DEFAULT_MANIFEST_PATH, 'utf8'));
  validateManifest(manifest, DEFAULT_MANIFEST_PATH);
  const dcp = manifest.imports.find(entry => entry.id === 'dcp-metadata');
  assert.ok(dcp, 'dcp-metadata import entry must exist');
  assert.ok(dcp.localPaths.includes('lib/include/captraw/dcp_metadata.hpp'));
  assert.ok(dcp.localPaths.includes('lib/src/dcp_metadata.cpp'));
  assert.deepEqual(dcp.upstreamPaths.map(entry => entry.path), ['src/engine/dcp.cc', 'src/engine/dcp.h']);

  const local = await auditImports({manifestPath: DEFAULT_MANIFEST_PATH, root: REPO_ROOT});
  assert.equal(local.errors.length, 0, errorsText(local));
  assert.equal(local.ok, true);
  assert.equal(local.upstreamChecked, false);
  assert.ok(local.imports >= 1);
  assert.ok(local.localFiles >= 2);

  const defaultCli = runCli('validate', '--json');
  assert.equal(defaultCli.status, 0, defaultCli.stderr);
  const defaultReport = JSON.parse(defaultCli.stdout);
  assert.equal(defaultReport.ok, true);
  assert.equal(defaultReport.manifest, DEFAULT_MANIFEST_PATH);
  assert.equal(defaultReport.root, REPO_ROOT);
  assert.equal(defaultReport.upstreamChecked, false);

  const candidate = process.env.CAPTRAW_ART_UPSTREAM_ROOT
    ?? join(tmpdir(), 'captraw-art-r4', `ART-${UPSTREAM.commit}`);
  if (!existsSync(join(candidate, 'src', 'engine', 'dcp.cc')) || !existsSync(join(candidate, 'src', 'engine', 'dcp.h'))) {
    t.skip(`extracted fixed ART tree not available at ${candidate}; set CAPTRAW_ART_UPSTREAM_ROOT to verify upstream hashes`);
    return;
  }

  const full = await auditImports({manifestPath: DEFAULT_MANIFEST_PATH, root: REPO_ROOT, upstreamRoot: candidate});
  assert.equal(full.errors.length, 0, errorsText(full));
  assert.equal(full.ok, true);
  assert.equal(full.upstreamChecked, true);
  assert.equal(full.upstreamFiles, local.upstreamFiles);
  assert.equal(full.localFiles, local.localFiles);

  const fullCli = runCli('validate', '--upstream-root', candidate, '--json');
  assert.equal(fullCli.status, 0, fullCli.stderr);
  const fullReport = JSON.parse(fullCli.stdout);
  assert.equal(fullReport.ok, true);
  assert.equal(fullReport.upstreamChecked, true);
  assert.equal(fullReport.upstreamRoot, resolve(candidate));
});
