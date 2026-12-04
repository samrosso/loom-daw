#pragma once

#include "../Graph/GraphTypes.h"

#include <cmath>

namespace loom
{

// Sequence mode's timing for MidiSwitch and AudioSwitch (GraphTypes.h's
// MidiSwitchMode comment): the step list is anchored at bar 1 (ppq 0) and
// loops forever, so which step plays is a pure function of the song
// position. Both processors read their own snapshot arrays through
// `stepAt (index) -> { PortId, lengthBeats }`, which also lets an empty
// authored list fall back to "every declared input, one Quantize length
// each" without materialising a second array.
//
// Step lengths are multiples of a sixteenth (snapSequenceStepBeats), exact in
// binary floating point, so the boundaries computed here land on exactly the
// same ppq values block after block.
struct SwitchSequenceCursor
{
    int stepIndex = -1;          // -1: no playable sequence
    PortId inputPort = 0;
    double stepStartBeat = 0.0;  // absolute ppq the step began at
    double stepEndBeat = 0.0;    // absolute ppq the next step begins at
};

template <typename StepAt>
[[nodiscard]] SwitchSequenceCursor switchSequenceAt (int stepCount, StepAt&& stepAt, double ppq) noexcept
{
    double total = 0.0;
    for (int i = 0; i < stepCount; ++i)
        total += stepAt (i).second;

    if (stepCount <= 0 || ! (total > 0.0))
        return {};

    const double loopStart = std::floor (ppq / total) * total;
    double stepStart = loopStart;

    for (int i = 0; i < stepCount; ++i)
    {
        const auto [port, length] = stepAt (i);
        const double stepEnd = stepStart + length;
        if (ppq < stepEnd || i == stepCount - 1)
            return { i, port, stepStart, stepEnd };
        stepStart = stepEnd;
    }

    return {};
}

} // namespace loom
