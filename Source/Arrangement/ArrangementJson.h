#pragma once

#include "ArrangementTypes.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    The bridge's JSON shape for ArrangementState, mirrored by ui/src/types.ts's
    Arrangement type (hand-synced, like every other bridge type):

        { lanes: [{ nodeId,
                    clips: [{ id, name, colour, start, length, kind, port }] }],
          markers: [{ id, name, colour, start }],
          songEnd, loopEnabled, loopStart, loopEnd, snap, nextId }

    `kind` is "input" | "off" | "auto". Beats everywhere. Decoding is lenient:
    anything missing or malformed falls back to the default, and
    ProjectController::setArrangement normalizes the result anyway.
*/
[[nodiscard]] juce::var arrangementToVar (const ArrangementState& state);
[[nodiscard]] ArrangementState arrangementFromVar (const juce::var& value);

} // namespace loom
