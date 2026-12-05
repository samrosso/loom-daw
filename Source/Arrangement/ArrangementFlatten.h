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
    Pure functions over ArrangementState: normalize, length, loop, flatten.
    No graph, ValueTree or GUI. Tests: ArrangementTests.cpp.
*/

// Every switch node mapped to its input ports, in order.
// A node missing here loses its lane.
using ArrangementSwitchInputs = std::map<NodeId, std::vector<PortId>>;

// Continuous params an automation lane may target.
using ArrangementAutomatableParams = std::set<std::pair<NodeId, uint32_t>>;

// Existing AudioLoop nodes. Other Audio Loop lanes drop.
using ArrangementAudioLoops = std::set<NodeId>;

// Existing PianoRoll nodes, same rule for Piano Roll lanes.
using ArrangementPianoRolls = std::set<NodeId>;

struct ArrangementTargets
{
    ArrangementSwitchInputs switches;
    ArrangementAutomatableParams automatable;
    ArrangementAudioLoops audioLoops;
    ArrangementPianoRolls pianoRolls;
};

// Enforces every ArrangementState invariant in place. Idempotent.
// Drops lanes with missing targets and duplicates.
// Overlaps trim the later clip. Stale inputs become Auto.
// Sorts and clamps everything. nextId stays above live ids.
void normalizeArrangement (ArrangementState& state, const ArrangementTargets& targets);

// Drops every automation lane. Kept for older tests.
void normalizeArrangement (ArrangementState& state, const ArrangementSwitchInputs& switches);

// The switch lane of `nodeId`. Never an automation, Audio Loop or Piano Roll lane.
[[nodiscard]] const ArrangementLane* findArrangementLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The automation lane for this node and param.
[[nodiscard]] const ArrangementLane* findArrangementAutomationLane (const ArrangementState& state, NodeId nodeId,
                                                                    uint32_t paramId) noexcept;

// The Audio Loop lane of `nodeId`.
[[nodiscard]] const ArrangementLane* findArrangementAudioLoopLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The Piano Roll lane of `nodeId`.
[[nodiscard]] const ArrangementLane* findArrangementPianoRollLane (const ArrangementState& state, NodeId nodeId) noexcept;

// The song end marker, in beats. 0 when the project has no song.
[[nodiscard]] double arrangementSongLengthBeats (const ArrangementState& state) noexcept;

// Loop region in beats. loopEndBeats 0 means whole song.
[[nodiscard]] std::pair<double, double> arrangementLoopRegion (const ArrangementState& state) noexcept;

// `segmentId` is the source clip, 0 for gaps.
struct FlatArrangementSegment
{
    double startPpq = 0.0;
    ArrangementSegmentKind kind = ArrangementSegmentKind::Auto;
    PortId inputPort = 0;
    uint32_t segmentId = 0;
};

// One lane over [0, songEnd), with Off in gaps.
// Equal adjacent Input or Off segments merge.
// Auto segments don't: entering one restarts Rotation or Trigger.
// Empty without a lane or song end.
[[nodiscard]] std::vector<FlatArrangementSegment> flattenArrangementLane (const ArrangementState& state, NodeId nodeId);

// False past maxFlatSegments. setArrangement then refuses the edit.
// Guards the audio side. Clip limits already prevent it.
[[nodiscard]] bool arrangementFitsFlatLimit (const ArrangementState& state);

// Clip id in effect at `ppq`. Empty in gaps.
[[nodiscard]] std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, NodeId nodeId, double ppq);

// Same, for any lane, switch or automation.
[[nodiscard]] std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, const ArrangementLane& lane,
                                                                      double ppq);

// Song-absolute automation curve for the audio side.
// Cut at song end. Empty without a song.
[[nodiscard]] AutomationCurve flattenAutomationLane (const ArrangementState& state, const ArrangementLane& lane);

} // namespace loom
