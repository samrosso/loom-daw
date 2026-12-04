// Writes THIRD_PARTY_NOTICES.txt: the licence text of every third-party
// component compiled into Loom.exe. MIT, BSD, ISC, zlib and OFL all require
// their notice to travel with a binary, so package.ps1 runs this and the
// installer ships the result next to Loom.exe.
//
// Usage: node scripts/third-party-notices.mjs [outFile]
// Default outFile: build/THIRD_PARTY_NOTICES.txt
//
// Fails, rather than writing a partial file, if any licence text is missing.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const outFile = path.resolve(process.argv[2] ?? path.join(repoRoot, 'build', 'THIRD_PARTY_NOTICES.txt'));
const juceModules = path.join(repoRoot, 'ThirdParty', 'JUCE', 'modules');

// Native code linked into Loom.exe. JUCE deps listed are the ones reachable
// from the modules in CMakeLists.txt's target_link_libraries, with the
// formats Loom enables (VST3, ASIO). Ableton Link and its bundled asio are
// header-only, compiled into Source/Sync/LinkSession.cpp. juce_javascript, juce_opengl, the LV2
// host and the AAX/AU plugin client are not linked.
const native = [
  { name: 'JUCE', licence: 'AGPLv3 (Loom uses JUCE under the AGPLv3 option)', file: path.join(repoRoot, 'ThirdParty', 'JUCE', 'LICENSE.md') },
  { name: 'FLAC (via JUCE)', licence: 'BSD', file: path.join(juceModules, 'juce_audio_formats', 'codecs', 'flac', 'Flac Licence.txt') },
  { name: 'Ogg Vorbis (via JUCE)', licence: 'BSD', file: path.join(juceModules, 'juce_audio_formats', 'codecs', 'oggvorbis', 'Ogg Vorbis Licence.txt') },
  { name: 'jpeglib (via JUCE)', licence: 'Independent JPEG Group License', file: path.join(juceModules, 'juce_graphics', 'image_formats', 'jpglib', 'README') },
  { name: 'libpng (via JUCE)', licence: 'zlib', file: path.join(juceModules, 'juce_graphics', 'image_formats', 'pnglib', 'LICENSE') },
  { name: 'zlib (via JUCE)', licence: 'zlib', file: path.join(juceModules, 'juce_core', 'zip', 'zlib', 'README') },
  { name: 'HarfBuzz (via JUCE)', licence: 'Old MIT', file: path.join(juceModules, 'juce_graphics', 'fonts', 'harfbuzz', 'COPYING') },
  { name: 'SheenBidi (via JUCE)', licence: 'Apache 2.0', file: path.join(juceModules, 'juce_graphics', 'unicode', 'sheenbidi', 'LICENSE') },
  { name: 'LunaSVG (via JUCE)', licence: 'MIT', file: path.join(juceModules, 'juce_graphics', 'drawables', 'lunasvg', 'LICENSE') },
  { name: 'PlutoVG (via JUCE)', licence: 'MIT', file: path.join(juceModules, 'juce_graphics', 'drawables', 'lunasvg', 'plutovg', 'LICENSE') },
  { name: 'VST3 SDK (via JUCE)', licence: 'MIT', file: path.join(juceModules, 'juce_audio_processors_headless', 'format_types', 'VST3_SDK', 'LICENSE.txt') },
  { name: 'pslextensions (via JUCE)', licence: 'Public domain', text: 'Public domain. No licence text.' },
  { name: 'Steinberg ASIO SDK (via JUCE)', licence: 'GPLv3 (Loom uses the GPLv3 option)', file: path.join(juceModules, 'juce_audio_devices', 'native', 'asio', 'LICENSE.txt') },
  { name: 'CLAP', licence: 'MIT', file: path.join(repoRoot, 'ThirdParty', 'clap', 'LICENSE') },
  { name: 'Ableton Link', licence: 'GPLv2 or later (Loom uses it under GPLv3)', file: path.join(repoRoot, 'ThirdParty', 'link', 'LICENSE.md') },
  { name: 'Asio standalone (via Ableton Link)', licence: 'Boost Software License 1.0', file: path.join(repoRoot, 'ThirdParty', 'link', 'modules', 'asio-standalone', 'LICENSE_1_0.txt') },
  { name: 'Microsoft WebView2 SDK loader (static)', licence: 'BSD-3-Clause', file: findWebView2Licence() },
];

// JUCE's own CMake globs these two NuGet folders for the WebView2 package.
function findWebView2Licence() {
  const roots = [
    path.join(process.env.LOCALAPPDATA ?? '', 'PackageManagement', 'NuGet', 'Packages'),
    path.join(os.homedir(), '.nuget', 'packages', 'microsoft.web.webview2'),
  ];
  for (const root of roots) {
    if (!fs.existsSync(root)) continue;
    const dirs = fs.readdirSync(root).filter(d => /webview2|^\d/i.test(d)).sort().reverse();
    for (const d of dirs) {
      const f = path.join(root, d, 'LICENSE.txt');
      if (fs.existsSync(f)) return f;
    }
  }
  return null;
}

// npm packages bundled into ui/dist (embedded in Loom.exe): every non-dev
// entry of the lockfile. juce-framework-frontend is part of JUCE, above.
function npmComponents() {
  const uiDir = path.join(repoRoot, 'ui');
  const lock = JSON.parse(fs.readFileSync(path.join(uiDir, 'package-lock.json'), 'utf8'));
  const out = [];
  for (const [key, entry] of Object.entries(lock.packages)) {
    if (!key.includes('node_modules/') || entry.dev || entry.devOptional || entry.link) continue;
    const name = key.slice(key.lastIndexOf('node_modules/') + 'node_modules/'.length);
    if (name === 'juce-framework-frontend') continue;
    const dir = path.join(uiDir, key);
    const found = fs.existsSync(dir) ? fs.readdirSync(dir).find(f => /^licen[cs]e/i.test(f)) : undefined;
    const item = { name: `${name} ${entry.version}`, licence: entry.license ?? 'unknown' };
    if (found) item.file = path.join(dir, found);
    else if (entry.license === 'MIT') item.text = mitText(dir);
    else item.file = null;
    out.push(item);
  }
  return out.sort((a, b) => a.name.localeCompare(b.name));
}

// A few MIT packages publish no LICENSE file. Rebuild the standard text
// from package.json's author, which is what the licence field asserts.
function mitText(dir) {
  const pkg = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
  const author = typeof pkg.author === 'string' ? pkg.author : pkg.author?.name;
  if (!author) return null;
  return `MIT License

Copyright (c) ${author.replace(/\s*<[^>]*>/, '')}

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
`;
}

const components = [...native, ...npmComponents()];
const missing = components.filter(c => c.text == null && (c.file == null || !fs.existsSync(c.file)));
if (missing.length) {
  console.error('No licence text found for:\n  ' + missing.map(c => c.name).join('\n  '));
  process.exit(1);
}

const rule = '='.repeat(78);
let body = `Loom third-party notices

Loom is free software: you can redistribute it and/or modify it under the
terms of the GNU Affero General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option)
any later version. See LICENSE.

Loom.exe includes the third-party components below. Each is listed with its
licence and the full licence text it ships under.

This software is based in part on the work of the Independent JPEG Group.

`;
body += components.map(c => `  ${c.name}  [${c.licence}]`).join('\n') + '\n';
for (const c of components) {
  const text = c.text ?? fs.readFileSync(c.file, 'utf8');
  body += `\n${rule}\n${c.name}\nLicence: ${c.licence}\n${rule}\n\n${text.replace(/\r\n/g, '\n').trimEnd()}\n`;
}

fs.mkdirSync(path.dirname(outFile), { recursive: true });
fs.writeFileSync(outFile, body.replace(/\n/g, '\r\n'));
console.log(`${components.length} components -> ${outFile}`);
