#pragma once

#include "../ProjectController.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <optional>
#include <utility>
#include <vector>

/*  Argument decoding shared between bridge modules.
    C++ works in enums and ids. Loose JS shapes stop here. */

namespace loom::bridge
{

// A malformed JS call must fail cleanly, not crash.
[[nodiscard]] inline bool hasArgs (const juce::Array<juce::var>& args, int count)
{
    return args.size() >= count;
}

// Bridge string to NodeKind, by registry wireName.
// Group kinds are not creatable by name. createGroup is the route.
[[nodiscard]] std::optional<NodeKind> nodeKindFromString (const juce::String& s);

// Decodes a PortKind from the frontend. nullopt if unknown.
[[nodiscard]] std::optional<PortKind> portKindFromString (const juce::String& s);

// [{ nodeId, x, y }]
[[nodiscard]] std::vector<ProjectController::NodeMove> nodeMovesFromVar (const juce::var& list);

// [{ clips: [{ samplePath, startBeat, lengthBeats, ... }] }]
[[nodiscard]] std::vector<AudioLoopTrackDescriptor> audioLoopTracksFromVar (const juce::var& tracksVar);

// [{ x, y, curve }]. Missing fields read 0.
// Not sorted or clamped. Each caller owns that.
[[nodiscard]] std::vector<CurveLfoPoint> curvePointsFromVar (const juce::var& pointsVar);

// For handlers that may instantiate a plugin.
// Falls back to test defaults with no device open.
[[nodiscard]] std::pair<double, int> currentDeviceRateAndBlockSize (juce::AudioDeviceManager& deviceManager);

} // namespace loom::bridge
