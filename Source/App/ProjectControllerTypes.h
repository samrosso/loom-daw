#pragma once

// ProjectController's result and value types, aliased there.

#include "../Graph/GraphTypes.h"

#include <utility>
#include <vector>

namespace loom
{

// One node's new position, for the move calls.
struct NodeMove
{
    NodeId id = invalidNodeId;
    juce::Point<float> position;
};

// Result of loadPlugin() and its variants.
struct PluginLoadResult
{
    NodeId id = invalidNodeId;      // invalidNodeId on failure.
    NodeDescriptor descriptor;      // only meaningful on success.
    juce::String error;             // only meaningful on failure.
};

// planFreeze()'s result, consumed by commitFreeze().
struct FreezePlan
{
    NodeId target = invalidNodeId;
    std::vector<NodeId> members;   // target first.
    int startBar = 0;              // 0-based.
    int bars = 0;
    double startBeats = 0.0;
    double lengthBeats = 0.0;
    juce::File file;
};

// loadDrumPadSamples()'s result.
struct DrumPadLoadResult { bool ok = false; int loaded = 0; int skipped = 0; };

// setPianoInputDevice()'s result.
struct PianoInputDeviceResult { bool ok = false; juce::String error; };

// setMidiOutputDevice()'s result.
struct MidiOutputDeviceResult { bool ok = false; juce::String error; bool superseded = false; };

// getSampleWaveformWindow()'s result.
struct SampleWaveformWindow
{
    bool ok = false;
    std::vector<float> minPeaks;
    std::vector<float> maxPeaks;
    double durationSeconds = 0.0;
    double windowStartSeconds = 0.0;
    double windowEndSeconds = 0.0;
};

// One ProjectController::syncPluginCrashState() entry.
struct CrashStateChange { NodeId nodeId; bool crashed; };

// One pollEdgeMeters() entry.
struct EdgeMeterLevel { EdgeId edgeId; float level; float rms; float rmsLeft; float rmsRight; int note;
                         float controlValue; float dominantTone; float peakLeft; float peakRight;
                         float truePeakLeft; float truePeakRight; uint32_t clipCount; PortKind kind;
                         bool readsPeaks; };

// getRecorderWaveform()'s result.
struct RecorderWaveformDelta { bool ok = false; std::vector<float> minPeaks; std::vector<float> maxPeaks; int count = 0; int generation = 0; };

// One ProjectController::getRecorderTakeHistory() entry.
struct RecorderTake { juce::String fileName; double durationSeconds; juce::int64 sizeBytes; juce::int64 recordedAtMs; int bitDepth; };

// One ProjectController::getMidiRecorderTakeHistory() entry.
struct MidiRecorderTake { double lengthBeats; int noteCount; juce::int64 recordedAtMs; };

// getResamplerWaveform()'s result.
struct ResamplerWaveformDelta { bool ok = false; std::vector<float> minPeaks; std::vector<float> maxPeaks; int count = 0; int generation = 0; };

// One Audio Loop's track list for setAudioLoopTracks.
struct AudioLoopTracksEdit
{
    NodeId id = 0;
    std::vector<AudioLoopTrackDescriptor> tracks;
    double loopLengthBeats = 0.0;
};

// One open take, for the recording push.
// `id` is unique per take. Only new
// points and changes are included.
struct RecordingTakeView
{
    uint32_t id = 0;
    juce::String laneKey;      // "nodeId:paramId" for automation, "nodeId" for switches.
    bool automation = true;
    double startBeats = 0.0;
    bool provisional = false;  // no lane yet, created at commit.
    std::vector<std::pair<double, float>> points;   // automation: beats, fraction.
    std::vector<std::pair<double, PortId>> changes; // switch: beats, port.
};

// Result of node and group preset saves.
struct PresetSaveResult
{
    bool ok = false;
    juce::String name;    // the auto-generated name on success.
    juce::String path;
    juce::String error;   // only meaningful when ok == false.
};

// What the last undo/redo changed in place.
// fullRebuild means the UI should refetch.
struct UndoOutcome
{
    bool fullRebuild = false;
    std::vector<NodeId> touchedNodeIds;
    std::vector<EdgeId> touchedEdgeIds;
};

} // namespace loom
