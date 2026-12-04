#pragma once

#include "../ProjectController.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <optional>
#include <utility>
#include <vector>

/*  Argument decoding shared by more than one bridge module. Everything on
    the C++ side works in enums and ids; the strings and loose JS shapes stop
    here. */

namespace loom::bridge
{

// Defensive: a malformed call from JS (wrong arg count/type) should fail
// cleanly, not crash the message thread.
[[nodiscard]] inline bool hasArgs (const juce::Array<juce::var>& args, int count)
{
    return args.size() >= count;
}

// Bridge string -> NodeKind. Each kind's string is its registry wireName.
// Group/GroupInput/GroupOutput are deliberately not creatable by name
// (ProjectController::createGroup is their only creation route), so a stray
// empty Group can never be spawned via the palette's generic path.
[[nodiscard]] std::optional<NodeKind> nodeKindFromString (const juce::String& s);

// The one place a PortKind is decoded FROM the frontend rather than only
// serialised to it (addGroupPort's and setTunnelKind's `kind` argument).
// nullopt for an unrecognised string.
[[nodiscard]] std::optional<PortKind> portKindFromString (const juce::String& s);

// [{ nodeId, x, y }], as moveNodes, spliceNodeOntoEdge and
// setOverviewNodePositions send it.
[[nodiscard]] std::vector<ProjectController::NodeMove> nodeMovesFromVar (const juce::var& list);

// AudioLoop tracks as AudioLoopEditor.tsx sends them: [{ clips: [{
// samplePath, startBeat, lengthBeats, sourceOffsetSeconds, ... }] }].
// Shared by setAudioLoopTracks and setArrangementAndAudioLoops.
[[nodiscard]] std::vector<AudioLoopTrackDescriptor> audioLoopTracksFromVar (const juce::var& tracksVar);

// Drawn curve points as every curve editor sends them: [{ x, y, curve }].
// Missing fields read as 0. Not sorted or clamped: each caller has its own
// contract for that.
[[nodiscard]] std::vector<CurveLfoPoint> curvePointsFromVar (const juce::var& pointsVar);

// Any handler that may instantiate a plugin (addNode, duplicate, undo/redo,
// a project load, a preset) needs a real sample rate and block size. Falls
// back to the defaults PluginHostingTests.cpp uses when no device is open.
[[nodiscard]] std::pair<double, int> currentDeviceRateAndBlockSize (juce::AudioDeviceManager& deviceManager);

} // namespace loom::bridge
