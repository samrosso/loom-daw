#pragma once

#include "ArrangementTypes.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    Bridge JSON for ArrangementState. Hand-synced with ui/src/types.ts.

        { lanes: [{ nodeId,
                    clips: [{ id, name, colour, start, length, kind, port }] }],
          markers: [{ id, name, colour, start }],
          songEnd, loopEnabled, loopStart, loopEnd, snap, nextId }

    `kind` is "input" | "off" | "auto". All times in beats.
    Decoding is lenient. setArrangement normalizes the result.
*/
[[nodiscard]] juce::var arrangementToVar (const ArrangementState& state);
[[nodiscard]] ArrangementState arrangementFromVar (const juce::var& value);

} // namespace loom
