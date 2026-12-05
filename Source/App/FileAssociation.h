#pragma once

#include <juce_core/juce_core.h>

namespace loom::fileassoc
{

/** Double-click-to-open for .loomproj files, per user in HKCU.

    Covers the registry and command-line parsing.
    The registry root is injectable for tests. */

inline constexpr const char* projectExtension = ".loomproj";
inline constexpr const char* progId = "Loom.Project";

/** The real per-user classes root. Trailing backslash included. */
inline constexpr const char* userClassesRoot = "HKEY_CURRENT_USER\\Software\\Classes\\";

/** First argument naming an existing .loomproj, else empty.
    Strips surrounding quotes. */
[[nodiscard]] juce::File findProjectFileArgument (const juce::StringArray& args);

/** Same, from one raw `anotherInstanceStarted` command line. */
[[nodiscard]] juce::File findProjectFileArgument (const juce::String& commandLine);

/** Registered open command. Both paths quoted, for spaces. */
[[nodiscard]] juce::String openCommandFor (const juce::File& executable);

/** True if .loomproj already launches `executable` via Loom. */
[[nodiscard]] bool isRegistered (const juce::File& executable, const juce::String& root = userClassesRoot);

/** Writes only if needed. True when in place after.
    Notifies Explorer for the real user root. */
bool registerAssociation (const juce::File& executable, const juce::String& root = userClassesRoot);

/** Removes Loom's ProgID. Never clobbers another app's claim. */
void unregisterAssociation (const juce::String& root = userClassesRoot);

} // namespace loom::fileassoc
