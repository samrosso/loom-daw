#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <vector>

namespace loom
{

/*  Factory presets: a built-in starter library of single-node presets for
    every node kind where a preset is musically meaningful (effects,
    instruments, modulators, MIDI tools, pattern sources).

    Each entry is a name plus a list of (param id, value) overrides on top
    of the kind's own fresh descriptor, so a preset can never carry a stale
    port/param layout: the descriptor is rebuilt from the kind's live
    buildDescriptor hook every time the files are written. Values are the
    param's native units (Hz, ms, dB, stepped index), never normalized.

    DESIGN NOTE: factory presets are not a separate read-only library. They
    are seeded once into the ordinary user preset folder
    (presetsRootFolder()), as plain .loompreset files, so they list, rename,
    delete and "Make Default" exactly like a user-saved preset with no new
    code path in the palette or the bridge. A manifest in the presets root
    records every preset already seeded, so a preset the user deletes or
    renames never comes back, and a preset added in a later Loom version
    still reaches an existing install. */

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

    // Non-param content: a Sequencer/PianoRoll pattern, a CurveLfo curve.
    // Runs after the param overrides. May be empty.
    std::function<void (NodeDescriptor&)> customize;
};

// The whole built-in library, in palette order per kind. Never contains a
// preset named "default" (that name auto-applies on node creation).
[[nodiscard]] const std::vector<FactoryPreset>& factoryPresets();

// The node a factory preset materializes as: the kind's fresh descriptor
// with the preset's overrides applied and its label set to the preset's
// name. id/position/parent stay invalid, the shape saveNodeAsPreset writes.
[[nodiscard]] NodeDescriptor buildFactoryPresetDescriptor (const FactoryPreset& preset);

// Writes every factory preset not yet recorded in `presetsRoot`'s seed
// manifest into its kind's group folder, then records it. A user preset
// that already uses the same name (case-insensitive) is left untouched and
// the factory one is recorded as seeded anyway. Returns how many files were
// written. Message thread; cheap after the first run (one manifest read).
int seedFactoryPresets (const juce::File& presetsRoot);

} // namespace loom
