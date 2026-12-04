#pragma once

#include <juce_core/juce_core.h>

namespace loom::webview2
{

/**
    Loom's whole UI is a WebView2 page. Windows 11 ships the Evergreen
    WebView2 Runtime, but a Windows 10 PC can lack it, and then the window
    would just stay blank.

    The loader itself is statically linked (NEEDS_WEBVIEW2 in
    CMakeLists.txt); only the runtime is an external dependency.
*/

/** The installed runtime's version, or an empty string if there is none. */
juce::String installedRuntimeVersion();

/** Returns true when the runtime is present. Otherwise asks the user, via a
    native dialog, whether to download and run Microsoft's Evergreen
    bootstrapper, and rechecks afterwards. Returns false if the user
    declines or the install fails; the caller should then quit. Blocking,
    message thread only, call before any WebBrowserComponent exists.
    Always true on non-Windows builds. */
bool ensureRuntimeAvailable();

} // namespace loom::webview2
