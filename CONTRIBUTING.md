# Contributing to Loom

Thanks for helping. Bug reports, fixes, new nodes and documentation are
all welcome.

## Before you start

- For a bug, open an issue with the bug report form. Steps to reproduce
  and the log file make most bugs quick to fix.
- For anything bigger than a small fix, open an issue first, so we can
  agree on the approach before you spend time on it.
- Loom is node-based on purpose. It has no tracks and no mixer view, and
  those are not planned.
- Security issues go through [SECURITY.md](SECURITY.md), not public
  issues.

## Building and testing

[README.md](README.md#building-from-source) covers the prerequisites.
Loom builds on Windows only.

```powershell
.\scripts\build.ps1                      # Release
.\scripts\build.ps1 -Config Debug
.\scripts\build.ps1 -Clean               # wipe build/ and ui/dist first
.\scripts\test.ps1
.\scripts\test.ps1 -SkipBuild -Filter "Suite1,Suite2"   # only the suites you touched
.\scripts\selftest.ps1                   # scripted sequence through the real UI bridge
.\scripts\audio-selftest.ps1             # opens a real audio device for about 2s
.\scripts\screenshot.ps1                 # screenshots the window to build\screenshot.png
.\scripts\css-audit.ps1                  # after a CSS or component change
```

`build.ps1` installs frontend dependencies, runs the Vite build, imports
the MSVC environment through `vcvars64.bat`, then builds with CMake. It
finds `node` and `npm` in `C:\Program Files\nodejs` even when they are
not on PATH. If you run `cmake` or `npm` by hand, check PATH first.

If the WebView2 SDK is missing, CMake's configure step says so. Install
it with:

```powershell
Register-PackageSource -provider NuGet -name nugetRepository -location https://www.nuget.org/api/v2
Install-Package Microsoft.Web.WebView2 -Scope CurrentUser -Source nugetRepository
```

The tests are compiled into `Loom.exe`, and `Loom.exe --run-tests` runs
them headlessly. The suite is deliberately small. It covers the graph,
persistence, undo, parallel rendering, timing, MIDI release and plugin
hosting. Please don't add per-node or helper suites, or benchmarks. A new
`*Tests.cpp` file goes in `target_sources` in `CMakeLists.txt` next to
the others. Close Loom before running the
tests. `loom.log` in `%APPDATA%\Loom\` records startup details and each
native call.

### Iterating on the UI

A development build serves the source tree's `ui/dist` when it exists,
so a UI-only change needs only `cd ui; npm run build` and a relaunch.
For live reload, configure with `-DLOOM_DEV_SERVER=ON` and run
`npm run dev`. Keep that flag off in release builds.

### Packaging

`.\scripts\package.ps1` builds Release with `-Ship` and writes the
installer, a portable zip and `SHA256SUMS.txt` to `build\installer`. It
needs Inno Setup 6.3 or newer. The fixture plugin tests fail in a ship
build, so run `test.ps1` on a normal build.

## Source layout

```
Source/App/            Entry point, main window, audio engine, settings, export
Source/App/Bridge/     The C++ side of the UI bridge, one module per domain
Source/Graph/          Graph model, transport, tempo map, modulation routing
Source/Graph/Render/   Parallel graph renderer
Source/Nodes/          One AudioProcessor per node kind
Source/Arrangement/    Arrangement timeline and automation
Source/Persistence/    Project state, undo and redo, save and load
Source/Midi/           MIDI controller input and MIDI Learn
Source/PluginHosting/  VST3 and CLAP hosting, scanning, the plugin sandbox
Source/Sync/           Ableton Link and MIDI clock sync
ui/src/                React and TypeScript frontend
ThirdParty/            JUCE, CLAP and Ableton Link submodules, JUCE patches
TestFixtures/          Small test plugins, built from source
examples/              Example projects, compiled into Loom.exe
```

## Rules the code relies on

These are not checked by the compiler, so review checks them.

- **Real-time safety.** Nothing reachable from the audio thread's
  `processBlock` may allocate, lock, throw or make a system call. Use
  atomics, `SmoothedValue` and lock-free hand-offs, as the existing nodes
  do.
- **Graph cycles.** Every connection goes through `GraphModel::connect`,
  which rejects a cycle unless it passes through a Feedback Delay node.
  Never add a connection to the `AudioProcessorGraph` directly.
- **The UI bridge.** Read
  [docs/juce-webview-bridge.md](docs/juce-webview-bridge.md) before
  changing `Source/App/Bridge/` or `ui/src/bridge.ts`.
  `ui/src/types.ts` mirrors `Source/Graph/GraphTypes.h` by hand, so change
  both together.
- **Design decisions.** The code records why it made a choice in a
  `DESIGN NOTE` comment. Add one when you make such a choice.
- **Styling.** Use the CSS variables, not raw colours or sizes, and the
  shared menu and checkbox components, not native `<select>` or
  checkboxes. `css-audit.ps1` flags the rest.
- **Plugin binaries.** Never commit one. The test plugins under
  `TestFixtures/` are built from source.
- **Dependencies.** Anything compiled into `Loom.exe` or bundled into the
  UI must be compatible with the AGPLv3. npm packages reach
  `THIRD_PARTY_NOTICES.txt` automatically. Add a native one to the
  `native` list in `scripts/third-party-notices.mjs`.

Follow the style of the file you are in. C++ uses JUCE's layout, with a
space before an opening parenthesis: `process (buffer)`.

## Pull requests

- One topic per pull request.
- Use a conventional commit subject, such as `fix(filter): ...` or
  `feat(nodes): ...`. Say why in the body, not only what.
- The tests pass, and a visible UI change comes with a screenshot.
- Describe how you tested it, especially anything that needs audio
  hardware or a plugin.

## Licence

Loom is under the GNU Affero General Public License, version 3 or later.
By submitting a contribution, you agree that it is licensed under the
same terms, and you confirm that you have the right to submit it.
