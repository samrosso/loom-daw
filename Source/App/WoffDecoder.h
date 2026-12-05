#pragma once

#include <juce_core/juce_core.h>

namespace loom::woff
{

/// JUCE loads only sfnt fonts, and ui/dist ships WOFF. Empty on bad input.
juce::MemoryBlock toSfnt (const void* data, size_t size);

} // namespace loom::woff
