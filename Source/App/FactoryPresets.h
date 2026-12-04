#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

/*  Built-in single-node presets, as overrides on fresh descriptors.
    So they never carry stale port layouts.
    Values are native units, never normalized.

    DESIGN NOTE: seeded once into the user preset folder.
    So they behave like user presets, no extra code.
    A manifest records seeds: deleted presets never return.
    Later additions still reach existing installs. */

struct FactoryPresetParam
{
    uint32_t id = 0;
    float value = 0.0f;
};

struct FactoryPreset
{
    NodeKind kind {};
    juce::String name;
    std::vector<FactoryPresetParam> params;

    // Non-param content, run after overrides. May be empty.
    std::function<void (NodeDescriptor&)> customize;
};

// Whole library, in palette order. Never named "default",
// which would auto-apply on node creation.
[[nodiscard]] const std::vector<FactoryPreset>& factoryPresets();

// Fresh descriptor plus overrides, labelled with the name.
// id/position/parent stay invalid, as saveNodeAsPreset writes.
[[nodiscard]] NodeDescriptor buildFactoryPresetDescriptor (const FactoryPreset& preset);

// Writes unseeded presets, returning the file count.
// Same-named user presets are kept and marked seeded.
// Message thread. Cheap after the first run.
int seedFactoryPresets (const juce::File& presetsRoot);

} // namespace loom
