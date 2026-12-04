#pragma once

#include "../Graph/GraphTypes.h"

#include <cmath>

namespace loom
{

// Sequence timing for both switches, anchored at ppq 0.
// Step lengths are sixteenth multiples, so exact in binary.
struct SwitchSequenceCursor
{
    int stepIndex = -1;          // -1: no playable sequence
    PortId inputPort = 0;
    double stepStartBeat = 0.0;  // absolute step start.
    double stepEndBeat = 0.0;    // absolute next start.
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
