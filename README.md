<p align="center">
  <img src="logo.svg" alt="Loom logo" width="128">
</p>

# Loom

Loom is a node-based desktop DAW for Windows. There are no fixed tracks
or channel strips. Every instrument, effect, modulator, send and
recorder is a node, and you build the signal flow by wiring them
together on a canvas.

![A full Loom patch: Piano Rolls, Sequencers and Drum Patterns driving Drum Kits, a Sampler and VST3 synths, with modulation and effects feeding a Mixer and Output](docs/screenshot.png)

## Download

Get the installer or the portable zip from the
[latest release](https://github.com/samrosso/loom-daw/releases/latest).
It needs Windows 10 or 11 x64 and the WebView2 Runtime, which Loom
offers to install if it is missing. Start with **File > Examples > First
Patch**.

Releases are not code-signed yet, so SmartScreen may warn on first run.
Choose "More info", then "Run anyway". Each release lists SHA-256
checksums and carries a GitHub build attestation.

## Features

- Audio, MIDI and modulation all travel as wires. Any native or plugin
  parameter can be modulated.
- Synths, samplers, drum kit, granular, sequencers, piano roll and
  looper.
- A full set of effects, meters with LUFS and true peak, and LFOs,
  envelopes and macros.
- VST3 and CLAP plugins, optionally in a separate process so a crash
  does not take the session down.
- Arrangement timeline with automation, tempo map, recording, freeze and
  song export.
- Ableton Link and MIDI clock sync, MIDI Learn, undo and autosave.

## Building from source

| | Verified with |
|---|---|
| CMake 3.20 or newer | 4.4.2 |
| MSVC C++ x64 toolset | 14.44 (VS 2022 Build Tools) |
| Windows SDK | 10.0.26100 |
| Node.js | 24 |
| WebView2 SDK (NuGet) | any version |

```powershell
git clone --recurse-submodules https://github.com/samrosso/loom-daw.git
cd loom-daw
.\scripts\build.ps1        # Release, writes build\Loom_artefacts\Release\Loom.exe
.\scripts\test.ps1
```

[CONTRIBUTING.md](CONTRIBUTING.md) covers UI iteration, packaging, the
other check scripts and the source layout.

## Contributing

Bug reports, fixes and new nodes are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security issues
privately, as [SECURITY.md](SECURITY.md) explains.

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io),
certificate by [SignPath Foundation](https://signpath.org).

Release binaries are built from this repository by GitHub Actions
([release.yml](.github/workflows/release.yml)). Signing is not active
yet. Once it is, each signing request needs manual approval.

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

Copyright (C) 2026 Samuel Rosso. Loom is free software under the
[GNU Affero General Public License](LICENSE), version 3 or later. It
comes with no warranty.

JUCE is used under its AGPLv3 option, the ASIO SDK under its GPLv3
option, and Ableton Link under the GPLv3. Other dependencies use
permissive licences. `THIRD_PARTY_NOTICES.txt`, shipped next to
Loom.exe, holds every licence text.

Ableton and Link are trademarks of Ableton AG. Loom is not affiliated
with or endorsed by Ableton.
