#pragma once

#include <juce_core/juce_core.h>

namespace loom::fileassoc
{

/** Double-click-to-open support for .loomproj files.

    Two halves. The registry half writes a per-user (HKCU, no admin rights)
    ProgID so Explorer launches Loom.exe "<path>" on a double-click. The
    command-line half finds that path again, both on a cold start
    (LoomApplication::initialise) and when an already-running Loom receives
    a second launch's command line (LoomApplication::anotherInstanceStarted).

    Free functions over a registry root string, so the tests can register
    under a throwaway key instead of the real HKCU\Software\Classes. */

inline constexpr const char* projectExtension = ".loomproj";
inline constexpr const char* progId = "Loom.Project";

/** The real per-user classes root. Trailing backslash included. */
inline constexpr const char* userClassesRoot = "HKEY_CURRENT_USER\\Software\\Classes\\";

/** First argument naming an existing .loomproj file, or juce::File{} if none.
    Arguments may still carry surrounding quotes; they are stripped here. */
[[nodiscard]] juce::File findProjectFileArgument (const juce::StringArray& args);

/** Same, from one raw command-line string (anotherInstanceStarted's form). */
[[nodiscard]] juce::File findProjectFileArgument (const juce::String& commandLine);

/** The exact open-command string registered for `executable`. Both paths are
    quoted, so a path with spaces (this repo's own "LOOM DAW") survives. */
[[nodiscard]] juce::String openCommandFor (const juce::File& executable);

/** True if `root` already maps .loomproj to Loom.Project and that ProgID's
    open command launches `executable`. */
[[nodiscard]] bool isRegistered (const juce::File& executable, const juce::String& root = userClassesRoot);

/** Writes the association, but only if isRegistered() says something
    differs, so a normal launch touches the registry not at all. Returns
    true if the association is in place afterwards. Notifies Explorer of the
    change when `root` is the real userClassesRoot. */
bool registerAssociation (const juce::File& executable, const juce::String& root = userClassesRoot);

/** Removes the Loom.Project ProgID, and the .loomproj extension key only if
    it still points at Loom.Project (never clobbers another app's claim). */
void unregisterAssociation (const juce::String& root = userClassesRoot);

} // namespace loom::fileassoc
