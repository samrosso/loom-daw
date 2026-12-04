#pragma once

#include "ArrangementTypes.h"

#include <utility>
#include <vector>

namespace loom
{

/**
    Automation record (the removed spec 2026-11-07-automation-record-design (git history)): writing one closed take into an arrangement lane.

    Pure free functions over ArrangementState, no graph, no ValueTree, so
    they are unit-tested on their own (ArrangementTests.cpp). The caller
    creates a missing lane first, then runs normalizeArrangement() on the
    result like every other write.

    A take always lands as one new clip over its span, never spliced into
    the clip it falls in: it stays visible, movable and deletable as one
    block. Every clip it overlaps is cut at the span's edges, its curve
    kept in place in the song, and the parts inside are removed.
*/

// One stamped knob value: song beats, and the fraction of the knob's
// sweep (paramValueToFraction's taper, the space automation clips use).
using AutomationTakePoint = std::pair<double, float>;

// One active-input change on a Clips node: song beats, and the input that
// became active. switchStopPortId or 0 means nothing plays: a gap.
using SwitchTakeChange = std::pair<double, PortId>;

enum class ArrangementTakeResult
{
    written,        // `state` now holds the take
    noLane,         // the target has no lane; `state` unchanged
    tooShort,       // shorter than arrangementMinClipBeats; dropped silently
    tooManyClips    // the lane would pass maxClipsPerLane; dropped, the UI toasts
};

// RDP tolerance, as a fraction of the knob's sweep. One constant to tune by
// ear (the spec's "Open risks").
constexpr float automationTakeThinTolerance = 0.005f;

// Name given to every recorded automation clip.
inline constexpr const char* automationTakeClipName = "Rec";

// Ramer-Douglas-Peucker over (beats, fraction) points, measured as vertical
// distance in fraction units. The tolerance doubles until at most
// `maxPoints` remain. Points must be sorted by beats; the first and last
// always survive.
[[nodiscard]] std::vector<AutomationTakePoint> thinAutomationTakePoints (const std::vector<AutomationTakePoint>& points,
                                                                         float tolerance, int maxPoints);

// Writes an automation take over [start, end) into the lane of (nodeId,
// paramId). `points` are in song beats; a final point at `end` holding the
// last value is added, so a held latch draws a flat line to the close.
// Then thinned, then cut and inserted as one new clip named "Rec" in the
// lane's color. Tension 0 throughout. On any result but `written`, `state`
// is left exactly as it was.
ArrangementTakeResult applyAutomationTake (ArrangementState& state, NodeId nodeId, uint32_t paramId, double start, double end,
                                           std::vector<AutomationTakePoint> points);

// Writes a switch take over [start, end) into `nodeId`'s switch lane.
// `changes` are sorted, the first at `start`. Each input runs until the
// next change or `end`; a Stop (or 0) change makes no clip. Neighbours with
// the same input merge. Clips are Input clips in the lane's color with an
// empty name, so the panel shows the input name.
ArrangementTakeResult applySwitchTake (ArrangementState& state, NodeId nodeId, double start, double end,
                                       const std::vector<SwitchTakeChange>& changes);

} // namespace loom
