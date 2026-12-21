// SPDX-License-Identifier: GPL-3.0-or-later
// Static guard for the Shell UI branding cleanup. License attribution in the
// Electron license dialog and source-file provenance comments are retained;
// user-facing renderer strings must use CaptRAW/product language only.
import test from 'node:test';
import assert from 'node:assert/strict';
import {readdirSync, readFileSync} from 'node:fs';
import {dirname, join, relative, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const sourceRoot = join(repoRoot, 'apps/desktop/src');
const forbidden = /\bART\b|RawTherapee|artraweditor/;

function sourceFiles(directory) {
  const result = [];
  for (const entry of readdirSync(directory, {withFileTypes: true})) {
    const full = join(directory, entry.name);
    if (entry.isDirectory()) result.push(...sourceFiles(full));
    else if (entry.isFile() && /\.(ts|tsx)$/.test(entry.name)) result.push(full);
  }
  return result;
}

function isCommentLine(line) {
  const trimmed = line.trimStart();
  return trimmed.startsWith('//') || trimmed.startsWith('*') ||
    trimmed.startsWith('/*');
}

test('renderer source has no non-comment ART/RawTherapee/artraweditor branding', () => {
  const files = sourceFiles(sourceRoot);
  assert.equal(files.length > 40, true, 'expected renderer source files');
  const violations = [];
  for (const file of files.sort()) {
    const lines = readFileSync(file, 'utf8').split(/\r?\n/);
    for (let index = 0; index < lines.length; index++) {
      const line = lines[index];
      if (isCommentLine(line)) continue;
      if (forbidden.test(line)) {
        violations.push(`${relative(repoRoot, file)}:${index + 1}: ${line.trim()}`);
      }
    }
  }
  assert.deepEqual(violations, [],
    `user-facing renderer branding remains:\n${violations.join('\n')}`);
});

test('replacement UI hints use product language and license dialog keeps attribution', () => {
  const app = readFileSync(join(sourceRoot, 'app/App.tsx'), 'utf8');
  const lens = readFileSync(join(sourceRoot, 'components/LensPanel.tsx'), 'utf8');
  const panels = readFileSync(join(sourceRoot, 'components/Panels.tsx'), 'utf8');
  assert.equal(app.includes("'默认显影'"), true);
  assert.equal(app.includes("'ART 默认显影'"), false);
  assert.equal(lens.includes('使用内置 Lab 色差边缘抑制'), true);
  assert.equal(panels.includes('按 HDR 白点扩展曲线范围'), true);
  const main = readFileSync(join(repoRoot, 'apps/desktop/electron/main.ts'), 'utf8');
  assert.equal(main.includes('CaptRAW 包含 ART、RawTherapee'), true,
    'license attribution in the Electron dialog must remain');
});

test('Electron menus and renderer markup keep only the license attribution line', () => {
  const desktopRoot = join(repoRoot, 'apps/desktop');
  const skipped = new Set(['node_modules', 'dist', 'out', 'build']);
  const files = [];
  function walk(directory) {
    for (const entry of readdirSync(directory, {withFileTypes: true})) {
      if (skipped.has(entry.name)) continue;
      const full = join(directory, entry.name);
      if (entry.isDirectory()) walk(full);
      else if (entry.isFile() && /\.(ts|js|mjs|html|css)$/.test(entry.name)) {
        files.push(full);
      }
    }
  }
  walk(desktopRoot);
  const allowed = [];
  const violations = [];
  for (const file of files.sort()) {
    const lines = readFileSync(file, 'utf8').split(/\r?\n/);
    for (let index = 0; index < lines.length; index++) {
      const line = lines[index];
      if (isCommentLine(line) || line.trimStart().startsWith('<!--')) continue;
      if (!forbidden.test(line)) continue;
      const isLicenseAttribution =
        line.includes('CaptRAW 包含 ART、RawTherapee') &&
        line.includes("message:'CaptRAW 许可证与版权'") &&
        line.includes("type:'info'");
      const record = `${relative(repoRoot, file).replaceAll('\\', '/')}:${index + 1}`;
      if (isLicenseAttribution) allowed.push(record);
      else violations.push(`${record}: ${line.trim()}`);
    }
  }
  assert.deepEqual(violations, [],
    `non-license Electron/asset branding remains:\n${violations.join('\n')}`);
  assert.equal(allowed.length, 1);
  assert.match(allowed[0], /^apps\/desktop\/electron\/main\.ts:\d+$/);
});
