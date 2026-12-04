#pragma once

#include "ArrangementTypes.h"
#include "../Graph/AutomationCurve.h"

#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace loom
{

/**
    Pure free functions over ArrangementState: normalization, song length,
    loop resolution and per-lane flattening. No graph, no ValueTree, no GUI,
    so they are unit-tested on their own (ArrangementTests.cpp).
*/

// What normalization needs to know about the graph: every switch node that
// exists (MidiSwitch or AudioSwitch), mapped to its current switchable
// input ports in declaration order. A node missing from this map is either
// gone or not a switch, and loses its lane.
using ArrangementSwitchInputs = std::map<NodeId, std::vector<PortId>>;

// Every (node, param) an automation lane may target: a real node's
// continuous, non-stepped param. A lane whose target is missing is dropped.
using ArrangementAutomatableParams = std::set<std::pair<NodeId, uint32_t>>;

// Every AudioLoop node that exists. An Audio Loop lane whose node is
// missing is dropped.
using ArrangementAudioLoops = std::set<NodeId>;

// Every PianoRoll node that exists, same rule for a Piano Roll lane.
using ArrangementPianoRolls = std::set<NodeId>;

struct ArrangementTargets
{
    ArrangementSwitchInputs switches;
    ArrangementAutomatableParams automatable;
    ArrangementAudioLoops audioLoops;
    ArrangementPianoRolls pianoRolls;
};

// Enforces every invariant in place: lanes only for existing switches,
// automatable params, AudioLoop and PianoRoll nodes, no duplicate lanes,
// no clips on an Audio Loop or Piano Roll lane, the lane limits; clips sorted,
// non-overlapping (a later clip loses the overlapped part, its curve
// shifted to match), at least arrangementMinClipBeats long, with unique
// non-zero ids; stale Input ports turned into Auto; automation points
// sorted, clamped into their clip and their ranges, at least one per
// clip; markers sorted with unique starts; tempo points sorted with unique
// starts after beat 0, tempos in range; meter changes sorted, one per bar,
// numerators in range; the song end and loop region clamped; nextId above
// every live id. Idempotent.
void normalizeArrangement (ArrangementState& state, const ArrangementTargets& targets);

// Switch lanes only: every automation lane is dropped. Kept for tests
// that predate automation lanes.
void normalizeArrangement (ArrangementState& state, const ArrangementSwitchInputs& switches);

// The switch lane of `nodeId`. Never an automation, Audio Loop or Piano Roll lane.
[[nodiscard]] const ArrangementLane* findArrangementLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The automation lane of (`nodeId`, `paramId`).
[[nodiscard]] const ArrangementLane* findArrangementAutomationLane (const ArrangementState& state, NodeId nodeId,
                                                                    uint32_t paramId) noexcept;

// The Audio Loop lane of `nodeId`.
[[nodiscard]] const ArrangementLane* findArrangementAudioLoopLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The Piano Roll lane of `nodeId`.
[[nodiscard]] const ArrangementLane* findArrangementPianoRollLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The song end marker, in beats. 0 when the project has no song.
[[nodiscard]] double arrangementSongLengthBeats (const ArrangementState& state) noexcept;

// The loop region the transport should use, in beats: loopEndBeats == 0
// resolves to the whole song.
[[nodiscard]] std::pair<double, double> arrangementLoopRegion (const ArrangementState& state) noexcept;

// One flattened segment of a lane: where it starts in song beats and what
// it does. `segmentId` is the clip it came from, 0 for a gap between clips.
struct FlatArrangementSegment
{
    double startPpq = 0.0;
    ArrangementSegmentKind kind = ArrangementSegmentKind::Auto;
    PortId inputPort = 0;
    uint32_t segmentId = 0;
};

// The lane of `nodeId` laid out over [0, songEnd), sorted: each clip, with
// Off in every gap. Two adjacent equal Input or Off segments are merged
// into one, since entering the second would change nothing; two adjacent
// Auto segments stay separate, because entering an Auto segment restarts
// the node's own Rotation or Trigger. Empty if the node has no lane or the
// project has no song end.
[[nodiscard]] std::vector<FlatArrangementSegment> flattenArrangementLane (const ArrangementState& state, NodeId nodeId);

// False when any lane would flatten past arrangementLimits::maxFlatSegments.
// ProjectController::setArrangement refuses such an edit. The clip limit
// keeps this true today; the check stays as the audio side's guard.
[[nodiscard]] bool arrangementFitsFlatLimit (const ArrangementState& state);

// The clip in effect on `nodeId`'s lane at song position `ppq`, by id.
// Empty in a gap, when the node has no lane, or outside the song.
[[nodiscard]] std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, NodeId nodeId, double ppq);

// Same, for any lane, switch or automation.
[[nodiscard]] std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, const ArrangementLane& lane,
                                                                      double ppq);

// An automation lane laid out in song beats for the audio side: each clip
// that starts before the song end, cut at the song end, its points made
// absolute. Empty when the project has no song.
[[nodiscard]] AutomationCurve flattenAutomationLane (const ArrangementState& state, const ArrangementLane& lane);

} // namespace loom
