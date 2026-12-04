#pragma once

#include "ArrangementTypes.h"

#include <utility>
#include <vector>

namespace loom
{

/**
    Writes one closed automation take into an arrangement lane.
    Pure functions, tested in ArrangementRecordingTests.cpp.
    Callers create missing lanes, then run normalizeArrangement().

    A take always lands as one new clip, never spliced.
    Overlapped clips are cut, keeping curves in place.
*/

// Song beats and knob sweep fraction.
using AutomationTakePoint = std::pair<double, float>;

// Song beats and new active input.
// switchStopPortId or 0 leaves a gap.
using SwitchTakeChange = std::pair<double, PortId>;

enum class ArrangementTakeResult
{
    written,        // `state` now holds the take
    noLane,         // the target has no lane; `state` unchanged
    tooShort,       // shorter than arrangementMinClipBeats; dropped silently
    tooManyClips    // the lane would pass maxClipsPerLane; dropped, the UI toasts
};

// Thinning tolerance, fraction of sweep. Tune by ear.
constexpr float automationTakeThinTolerance = 0.005f;

// Name given to every recorded automation clip.
inline constexpr const char* automationTakeClipName = "Rec";

// Ramer-Douglas-Peucker on vertical distance. Points sorted by beats.
// Tolerance doubles until at most `maxPoints` remain.
[[nodiscard]] std::vector<AutomationTakePoint> thinAutomationTakePoints (const std::vector<AutomationTakePoint>& points,
                                                                         float tolerance, int maxPoints);

// Writes [start, end) into this node param's lane.
// `points` are song beats. Last value holds to `end`.
// Result is one thinned clip named "Rec".
// Unless `written`, `state` is unchanged.
ArrangementTakeResult applyAutomationTake (ArrangementState& state, NodeId nodeId, uint32_t paramId, double start, double end,
                                           std::vector<AutomationTakePoint> points);

// Writes a switch take into `nodeId`'s lane.
// `changes` are sorted, the first at `start`.
// Equal neighbors merge. Stop or 0 makes no clip.
ArrangementTakeResult applySwitchTake (ArrangementState& state, NodeId nodeId, double start, double end,
                                       const std::vector<SwitchTakeChange>& changes);

} // namespace loom
