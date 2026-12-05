#pragma once

#include <juce_core/juce_core.h>

namespace loom::webview2
{

/**
    Windows 10 may lack the WebView2 Runtime.
    That leaves a blank window. The loader is static.
*/

/** The installed runtime's version, empty if none. */
juce::String installedRuntimeVersion();

/** True if the runtime is present or gets installed.
    Asks first; false means quit. Blocking, message thread,
    before any WebBrowserComponent. Always true elsewhere. */
bool ensureRuntimeAvailable();

} // namespace loom::webview2
