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

[README.md](README.md#building-from-source) covers the prerequisites and
the build. Loom builds on Windows only.

```powershell
.\scripts\build.ps1
.\scripts\test.ps1
.\scripts\test.ps1 -SkipBuild -Filter "Suite1,Suite2"   # only the suites you touched
.\scripts\css-audit.ps1                                 # after a CSS or component change
```

The tests are compiled into `Loom.exe`. A new `*Tests.cpp` file goes in
`target_sources` in `CMakeLists.txt` next to the others. Close Loom
before running the tests.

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
- **Design decisions.** Where the code departs from the original design
  in [docs/loom-build-guide.md](docs/loom-build-guide.md), it says why in
  a `DESIGN NOTE` comment. Add one when you make such a choice.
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
