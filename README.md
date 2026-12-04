<p align="center">
  <img src="logo.svg" alt="Loom logo" width="128">
</p>

# Loom

Loom is a node-based desktop DAW for Windows. There are no fixed tracks
or channel strips. Every instrument, effect, modulator, send and
recorder is a node, and you build the signal flow by wiring them
together on a canvas.

The audio engine is C++20 on JUCE. The interface is React and TypeScript,
rendered inside the app through WebView2.

![A Loom patch: Sequencers and a Piano Roll driving Samplers and VST3 synths through Delay, Filter and sidechain Duck into a Mixer and the Output](docs/screenshot.png)

## Download

Get the installer or the portable zip from the
[latest release](https://github.com/samrosso/loom-daw/releases/latest).
New to Loom? Open **File > Examples > First Patch** to start from a working
patch.

- Windows 10 or 11, x64.
- The WebView2 Runtime. It ships with Windows 11. On Windows 10, Loom
  offers to install it on first launch, and the installer includes it.
- Releases are not code-signed yet, so Windows SmartScreen may warn on
  first run. Choose "More info", then "Run anyway". Signing is coming
  through SignPath Foundation, see the [code signing policy](#code-signing-policy).
- Each release lists SHA-256 checksums in `SHA256SUMS.txt`. GitHub Actions
  builds the assets and attests their provenance. Check a download with
  `gh attestation verify <file> --repo samrosso/loom-daw`.

## Features

**The graph**

- Audio, MIDI and control-rate modulation all travel as wires between nodes.
- Any native or plugin parameter can take modulation from any Control output.
- Feedback loops are allowed through a dedicated Feedback Delay node.
- Nodes can be grouped, with chosen parameters exposed on the group.
- Tunnel nodes carry a signal across the canvas without a visible cable.
- The graph renders in parallel across real-time worker threads.

**Instruments and sources**

- Oscillator with wavetable drawing, unison and FM.
- Sampler, Drum Kit with 16 pads, Granular, Noise.
- Piano Roll, Sequencer, Drum Pattern and Arpeggiator pattern sources.
- Audio Loop with time-stretched clips, Looper, Resampler.
- Hardware audio input and MIDI keyboard input.

**Effects**

- Filter, 8-band Parametric EQ, Compressor, Limiter, Gate, Saturation.
- Delay, Reverb, Chorus, Phaser, Flanger, Pitch Shifter, Vocoder.
- Band Splitter, Stereo Utility, Fade, mixer and switching nodes.
- Meters with true peak, LUFS loudness, spectrum and stereo correlation.

**Modulation and MIDI**

- LFO, drawn Curve LFO, Envelope, Envelope Follower, Macro knobs and buttons.
- Math, MIDI to Control, Pitch Tracker, Scale Fit, Transpose, Velocity.
- MIDI controller mapping with MIDI Learn.
- MIDI output to external gear, with clock.

**Plugins**

- VST3 and CLAP instruments and effects, including sidechain buses.
- Plugins can run in a separate process, so a crashing plugin does not
  take the session down with it.
- Plugin scanning is crash-isolated too.

**Arrangement and transport**

- Arrangement timeline with automation lanes and automation recording.
- Tempo map with tempo ramps and time signature changes.
- Audio and MIDI recording, freezing parts of the graph.
- Sync to Ableton Link or an external MIDI clock.
- Song export to an audio file.

**Projects**

- Save and load `.loomproj` files, with undo and redo and autosave.
- Presets for nodes and node groups.

## Building from source

### Prerequisites

| | Verified with |
|---|---|
| CMake 3.20 or newer | 4.4.2 |
| MSVC C++ x64 toolset | 14.44 (VS 2022 Build Tools; the full IDE is not required) |
| Windows SDK | 10.0.26100 |
| Node.js | 24 |
| WebView2 SDK (NuGet) | 1.0.3485.44 |

Clone with submodules. JUCE, CLAP and Ableton Link are vendored under
`ThirdParty/`:

```powershell
git clone --recurse-submodules https://github.com/samrosso/loom-daw.git
# or, in an existing clone:
git submodule update --init --recursive
```

If the WebView2 SDK is missing, CMake's configure step says so. Install it
with:

```powershell
Register-PackageSource -provider NuGet -name nugetRepository -location https://www.nuget.org/api/v2
Install-Package Microsoft.Web.WebView2 -Scope CurrentUser -Source nugetRepository
```

Any version works. JUCE globs the local NuGet folder rather than pinning one.

### Build

```powershell
.\scripts\build.ps1                      # Release
.\scripts\build.ps1 -Config Debug
.\scripts\build.ps1 -Clean               # wipe build/ and ui/dist first
.\scripts\build.ps1 -Generator vs        # MSBuild instead of Ninja
.\scripts\build.ps1 -Ship                # distribution build, see Packaging
```

One command does everything. It installs frontend dependencies if needed,
runs the Vite build, imports the MSVC environment through `vcvars64.bat`,
then configures and builds with CMake. The result is a single
self-contained `build\Loom_artefacts\<Config>\Loom.exe`. The MSVC runtime
and the WebView2 loader are linked statically, and the UI is embedded.

The script finds `node` and `npm` in `C:\Program Files\nodejs` even when
they are not on PATH. If you run `cmake` or `npm` by hand, check PATH first.

### Iterating on the UI

In a development build, when the source tree's `ui/dist` exists, the app
serves it instead of the embedded copy, so a UI-only change needs no C++
rebuild:

```powershell
cd ui; npm run build
```

Then relaunch `Loom.exe`. For live reload, configure with
`-DLOOM_DEV_SERVER=ON` and run `npm run dev`. Keep that flag off in
release builds, since it lets the app load from an external origin.

### Packaging

```powershell
.\scripts\package.ps1
```

Builds Release with `-Ship`, which sets the CMake option `LOOM_SHIP`.
That exe serves only its embedded UI and holds no path from the build
machine. The script checks that, checks the exe imports no VC++ runtime
DLL, and gathers third-party licences into `THIRD_PARTY_NOTICES.txt`.
It then writes the installer, a portable zip of the exe with its licence
files, and
`SHA256SUMS.txt` to `build\installer`. It needs Inno Setup 6.3 or newer:
`winget install --id JRSoftware.InnoSetup -e`.

The tests that load the fixture plugins fail in a ship build, since it
holds no fixture paths. Run `test.ps1` on a normal build. The next
`build.ps1` without `-Ship` switches back.

## Testing

```powershell
.\scripts\test.ps1
.\scripts\test.ps1 -SkipBuild -Filter Suite1,Suite2
```

There is no separate test binary. Every `*Tests.cpp` file is compiled into
`Loom.exe`, and `Loom.exe --run-tests` runs them headlessly. It exits
non-zero on failure. The plugin hosting and sandbox tests launch real
child processes and crash real test plugins, built from source under
`TestFixtures/`.

Other checks:

```powershell
.\scripts\selftest.ps1        # drives a scripted sequence through the real UI bridge
.\scripts\audio-selftest.ps1  # opens a real audio device, Sine to Gain to Output, about 2s
.\scripts\screenshot.ps1      # launches and screenshots the window to build\screenshot.png
.\scripts\css-audit.ps1       # flags raw colors and sizes in the CSS
```

`loom.log` in `%APPDATA%\Loom\` records startup details and each native
call.

## Source layout

```
Source/App/            Entry point, main window, ProjectController, audio
                       engine, settings, export, file and preset helpers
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
TestFixtures/          Small test plugins, built from source, never committed as binaries
scripts/               Build, test, package and check scripts
installer/             Inno Setup script
examples/              Example projects, compiled into Loom.exe for File > Examples
docs/                  The original design spec and the WebView bridge notes
```

Before touching `Source/App/Bridge/` or `ui/src/bridge.ts`, read
[docs/juce-webview-bridge.md](docs/juce-webview-bridge.md). The original
design spec is [docs/loom-build-guide.md](docs/loom-build-guide.md). Its
code samples are pseudocode, and the code has moved on from it in places.
Look for `DESIGN NOTE` comments in the source, which record each such
decision.

## Contributing

Bug reports, fixes and new nodes are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security issues
privately, as [SECURITY.md](SECURITY.md) explains.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io),
certificate by [SignPath Foundation](https://signpath.org).

Release binaries are built from this repository by GitHub Actions
([release.yml](.github/workflows/release.yml)) and signed only after
manual approval of each signing request.

| Role | Members |
|---|---|
| Committers and reviewers | [Samuel Rosso](https://github.com/samrosso) |
| Approvers | [Samuel Rosso](https://github.com/samrosso) |

Privacy: this program will not transfer any information to other
networked systems unless specifically requested by the user or the person
installing or operating it. Loom joins an Ableton Link session on the
local network only when you pick Link as the sync source. On Windows 10
without the WebView2 Runtime, it downloads the Runtime from Microsoft only
after you agree.

## Licence

Copyright (C) 2026 Samuel Rosso.

Loom is free software: you can redistribute it and/or modify it under the
terms of the GNU Affero General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option)
any later version. The full text is in [LICENSE](LICENSE).

Loom is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License for
more details.

Third-party components:

- JUCE 9 is used under its AGPLv3 option.
- The Steinberg ASIO SDK headers bundled with JUCE are used under their
  GPLv3 option, which is compatible with the AGPLv3.
- Ableton Link is under the GPLv2 or later, used here under the GPLv3.
  Its bundled asio library is under the Boost Software License.
- CLAP, the VST3 SDK, the WebView2 SDK loader and the frontend's npm
  dependencies are under permissive licences: MIT, BSD, ISC, zlib, OFL.

`scripts/package.ps1` runs `scripts/third-party-notices.mjs`, which
gathers every bundled component's licence text into
`THIRD_PARTY_NOTICES.txt`. The installer puts it and `LICENSE` next to
Loom.exe.

Ableton and Link are trademarks of Ableton AG. Loom is not affiliated
with or endorsed by Ableton.
