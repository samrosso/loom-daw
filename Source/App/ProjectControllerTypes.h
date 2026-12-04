#pragma once

// Result and value types of ProjectController's public API, moved out of
// the class to keep ProjectController.h navigable. The class aliases each
// one, so ProjectController::X still names them.

#include "../Graph/GraphTypes.h"

#include <utility>
#include <vector>

namespace loom
{

// One node's new canvas position: ProjectController::moveNodes() and setOverviewNodePositions().
struct NodeMove
{
    NodeId id = invalidNodeId;
    juce::Point<float> position;
};

// ProjectController::loadPlugin()'s result, shared by its sandboxed and instantiate variants.
struct PluginLoadResult
{
    NodeId id = invalidNodeId;      // invalidNodeId on failure
    NodeDescriptor descriptor;      // only meaningful on success
    juce::String error;             // only meaningful on failure
};

// ProjectController::planFreeze()'s result, consumed by commitFreeze().
struct FreezePlan
{
    NodeId target = invalidNodeId;
    std::vector<NodeId> members;   // target first
    int startBar = 0;              // 0-based
    int bars = 0;
    double startBeats = 0.0;
    double lengthBeats = 0.0;
    juce::File file;
};

// ProjectController::loadDrumPadSamples()'s result, see its comment.
struct DrumPadLoadResult { bool ok = false; int loaded = 0; int skipped = 0; };

// ProjectController::setPianoInputDevice()'s result, see its comment.
struct PianoInputDeviceResult { bool ok = false; juce::String error; };

// ProjectController::setMidiOutputDevice()'s result, see its comment.
struct MidiOutputDeviceResult { bool ok = false; juce::String error; bool superseded = false; };

// ProjectController::getSampleWaveformWindow()'s result, see its comment.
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

// One ProjectController::pollEdgeMeters() entry, fields described there.
struct EdgeMeterLevel { EdgeId edgeId; float level; float rms; float rmsLeft; float rmsRight; int note;
                         float controlValue; float dominantTone; float peakLeft; float peakRight;
                         float truePeakLeft; float truePeakRight; uint32_t clipCount; };

// ProjectController::getRecorderWaveform()'s result, see its comment.
struct RecorderWaveformDelta { bool ok = false; std::vector<float> minPeaks; std::vector<float> maxPeaks; int count = 0; int generation = 0; };

// One ProjectController::getRecorderTakeHistory() entry.
struct RecorderTake { juce::String fileName; double durationSeconds; juce::int64 sizeBytes; juce::int64 recordedAtMs; int bitDepth; };

// One ProjectController::getMidiRecorderTakeHistory() entry.
struct MidiRecorderTake { double lengthBeats; int noteCount; juce::int64 recordedAtMs; };

// ProjectController::getResamplerWaveform()'s result, see its comment.
struct ResamplerWaveformDelta { bool ok = false; std::vector<float> minPeaks; std::vector<float> maxPeaks; int count = 0; int generation = 0; };

// One Audio Loop's whole track list, as ProjectController::setAudioLoopTracks takes it.
struct AudioLoopTracksEdit
{
    NodeId id = 0;
    std::vector<AudioLoopTrackDescriptor> tracks;
    double loopLengthBeats = 0.0;
};

// One open take, for the arrangement-recording push. `id` is unique per
// take, so a lane that closes and latches again within one push window
// reads as a new take. Only the points/changes added since the last
// ProjectController::collectRecordingTakes() call are included.
struct RecordingTakeView
{
    uint32_t id = 0;
    juce::String laneKey;      // "nodeId:paramId" for automation, "nodeId" for a switch lane
    bool automation = true;
    double startBeats = 0.0;
    bool provisional = false;  // no lane yet: one is created at commit
    std::vector<std::pair<double, float>> points;   // automation: (beats, fraction)
    std::vector<std::pair<double, PortId>> changes; // switch: (beats, port)
};

// ProjectController::saveNodeAsPreset() and saveGroupAsPreset()'s result.
struct PresetSaveResult
{
    bool ok = false;
    juce::String name;    // the auto-generated display name ("Preset", "Preset 2", ...) on success
    juce::String path;
    juce::String error;   // only meaningful when ok == false
};

// What the last ProjectController::undo() or redo() changed in place, for the bridge's
// delta reply: nodes and edges the step touched in the tree. Adds and
// removes the bridge diffs itself. fullRebuild means the whole graph
// was rebuilt and the UI should refetch it.
struct UndoOutcome
{
    bool fullRebuild = false;
    std::vector<NodeId> touchedNodeIds;
    std::vector<EdgeId> touchedEdgeIds;
};

} // namespace loom
