#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace loom
{

// Captures the whole top-level window, WebView included.
// createComponentSnapshot misses WebView2, so this uses PrintWindow.
// Invalid image on failure or off Windows. Message thread.
[[nodiscard]] juce::Image captureTopLevelWindow (juce::Component& componentInWindow);

} // namespace loom
