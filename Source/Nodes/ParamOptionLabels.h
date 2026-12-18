#pragma once

#include <juce_core/juce_core.h>

namespace loom
{

// Stepped param choice names, by wire kind and name.
// Index i names value rangeStart + i. Empty means numeric.
// Orders follow each processor's enum or table.
[[nodiscard]] juce::StringArray paramOptionLabels (const juce::String& wireKind, const juce::String& paramName);

} // namespace loom
