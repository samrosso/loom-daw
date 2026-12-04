// Recorder, Mixer and MIDI Recorder takes: arming, finalizing, take
// history, waveforms and export.

#include "ProjectController.h"
#include "../Nodes/NodeKindTraits.h"
#include "MidiFileIO.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/RecorderProcessor.h"

#include <algorithm>

namespace loom
{

juce::File ProjectController::recordingsFolderForCurrentProject() const
{
    if (currentProjectFile != juce::File{} && currentProjectFile.existsAsFile())
        return currentProjectFile.getSiblingFile ("Recorded Takes");

    // Same per-machine data root AppSettings::defaultSettingsFile() already
    // establishes (userApplicationDataDirectory/Loom/...) — reused here
    // rather than invented afresh, for an unsaved project with nowhere
    // sensible on disk yet to sit next to. See this method's own doc
    // comment in the header for the full rationale.
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Loom").getChildFile ("Recorded Takes");
}

void ProjectController::prepareArmedRecorderTakes()
{
    const auto folder = recordingsFolderForCurrentProject();

    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::Recorder)
            continue;

        if (auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id)))
            if (recorder->isArmed())
                recorder->armAndPrepare (folder);
    }
}

void ProjectController::finalizeRecorderTakes (std::optional<NodeId> onlyNode)
{
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::Recorder || (onlyNode.has_value() && *onlyNode != id))
            continue;

        if (auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id)))
            recorder->finalizeActiveTake();
    }
}

namespace
{
    // "<prefix> - Take N.wav", N one past the highest already in `folder`
    // for this exact prefix - same scan-fresh numbering as Recorder's
    // "Take N.wav", kept per channel so each input has its own sequence.
    juce::File nextMixerTakeFile (const juce::File& folder, const juce::String& prefix)
    {
        const auto stem = prefix + " - Take ";
        int highest = 0;

        for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, stem + "*.wav"))
        {
            const auto numberText = file.getFileNameWithoutExtension().fromFirstOccurrenceOf (stem, false, false);
            if (numberText.containsOnly ("0123456789"))
                highest = juce::jmax (highest, numberText.getIntValue());
        }

        return folder.getChildFile (stem + juce::String (highest + 1) + ".wav");
    }
}

bool ProjectController::armRecordAtNextBar (NodeId id, uint32_t paramId)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr)
        return false;

    // The bar wait is raised before the arm, so the audio thread never sees
    // the channel armed without it and starts early.
    if (desc->kind == NodeKind::Recorder && paramId == RecorderProcessor::armParamId)
    {
        auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id));
        if (recorder == nullptr)
            return false;
        recorder->requestStartAtNextBar();
    }
    else if (desc->kind == NodeKind::Mixer && paramId > MixerProcessor::recordArmParamBase
             && paramId <= MixerProcessor::recordArmParamBase + (uint32_t) MixerProcessor::maxInputs)
    {
        auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id));
        if (mixer == nullptr)
            return false;
        mixer->requestChannelStartAtNextBar ((int) (paramId - MixerProcessor::recordArmParamBase - 1));
    }
    else
    {
        return false;
    }

    setParam (id, paramId, 1.0f);
    return true;
}

bool ProjectController::setMuteAtNextBar (NodeId id, uint32_t paramId, bool muted)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Mixer || paramId <= MixerProcessor::muteParamBase
        || paramId > MixerProcessor::muteParamBase + (uint32_t) MixerProcessor::maxInputs)
        return false;

    auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id));
    if (mixer == nullptr)
        return false;

    // The flag rides the very write setParam makes. Cleared after, in case
    // setParam returned early (a frozen node) and never consumed it.
    const auto pairIndex = (int) (paramId - MixerProcessor::muteParamBase - 1);
    mixer->quantizeNextMute (pairIndex);
    setParam (id, paramId, muted ? 1.0f : 0.0f);
    mixer->quantizeNextMute (pairIndex, false);
    return true;
}

void ProjectController::prepareArmedMixerTakes()
{
    const auto folder = recordingsFolderForCurrentProject();

    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::Mixer)
            continue;

        auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id));
        if (mixer == nullptr)
            continue;

        const auto mixerName = desc.name.isNotEmpty() ? desc.name : juce::String ("Mixer");

        // Input pair N is the Nth audio input port in array order - the
        // same positional scheme MixerProcessor's class comment describes.
        int pairIndex = 0;
        for (const auto& port : desc.ports)
        {
            if (port.kind != PortKind::Audio || port.direction != PortDirection::In)
                continue;

            const auto armId = MixerProcessor::recordArmParamBase + (uint32_t) (pairIndex + 1);
            const auto armed = std::any_of (desc.params.begin(), desc.params.end(), [armId] (const ParamDescriptor& p)
                                            { return p.id == armId && p.defaultValue >= 0.5f; });

            if (armed && ! mixer->hasChannelTakeInFlight (pairIndex))
            {
                const auto prefix = juce::File::createLegalFileName (mixerName + " - " + port.name);
                mixer->prepareChannelTake (pairIndex, nextMixerTakeFile (folder, prefix));
            }

            ++pairIndex;
        }
    }
}

void ProjectController::finalizeMixerTakes (std::optional<NodeId> onlyNode)
{
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::Mixer || (onlyNode.has_value() && *onlyNode != id))
            continue;

        if (auto* mixer = dynamic_cast<MixerProcessor*> (graphModel.getLiveProcessor (id)))
            mixer->finalizeAllChannelTakes();
    }
}

void ProjectController::prepareArmedMidiRecorderTakes()
{
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::MidiRecorder)
            continue;

        if (auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (graphModel.getLiveProcessor (id)))
            if (midiRecorder->isArmed())
                midiRecorder->armAndPrepare();
    }
}

bool ProjectController::finalizeMidiRecorderTakes (std::vector<NodeId>* committedNodeIds, std::optional<NodeId> onlyNode)
{
    bool committedAny = false;
    for (const auto& [id, desc] : graphModel.getAllNodes())
    {
        if (desc.kind != NodeKind::MidiRecorder || (onlyNode.has_value() && *onlyNode != id))
            continue;

        auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (graphModel.getLiveProcessor (id));
        if (midiRecorder == nullptr)
            continue;

        // Auto-commits a freshly finalized take as this node's own
        // live/persisted pattern - see setMidiRecorderNotes()'s own comment
        // and NodeKind::MidiRecorder's "freeze, don't loop" scope decision:
        // the captured pattern is data on the node, never played back by it.
        const auto result = midiRecorder->finalizeActiveTake();
        if (result.committed)
        {
            setMidiRecorderNotes (id, result.notes, result.lengthBeats);
            committedAny = true;
            if (committedNodeIds != nullptr)
                committedNodeIds->push_back (id);
        }
    }
    return committedAny;
}

ProjectController::RecorderWaveformDelta ProjectController::getRecorderWaveform (NodeId id, int sinceCount) const
{
    RecorderWaveformDelta result;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Recorder)
        return result;

    auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id));
    if (recorder == nullptr)
        return result;

    const auto delta = recorder->getWaveformSince (sinceCount);
    result.ok = true;
    result.minPeaks = delta.minPeaks;
    result.maxPeaks = delta.maxPeaks;
    result.count = delta.count;
    result.generation = delta.generation;
    return result;
}

std::vector<ProjectController::RecorderTake> ProjectController::getRecorderTakeHistory (NodeId id) const
{
    std::vector<RecorderTake> result;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Recorder)
        return result;

    if (auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id)))
        for (const auto& take : recorder->getTakeHistory())
            result.push_back ({ take.fileName, take.durationSeconds, take.sizeBytes,
                                 static_cast<juce::int64> (take.recordedAt.toMilliseconds()), take.bitDepth });

    return result;
}

bool ProjectController::exportRecorderTake (NodeId id, int takeIndex, const juce::File& destination)
{
    lastRecorderExportError.clear();

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::Recorder)
    {
        lastRecorderExportError = "not a Recorder node";
        return false;
    }

    auto* recorder = dynamic_cast<RecorderProcessor*> (graphModel.getLiveProcessor (id));
    if (recorder == nullptr)
    {
        lastRecorderExportError = "Recorder node has no live processor";
        return false;
    }

    const auto source = recorder->getTakeFile (takeIndex);
    if (source == juce::File{} || ! source.existsAsFile())
    {
        lastRecorderExportError = "take no longer exists on disk: " + source.getFullPathName();
        return false;
    }

    if (! source.copyFileTo (destination))
    {
        lastRecorderExportError = "failed to copy to: " + destination.getFullPathName();
        return false;
    }

    return true;
}

std::vector<ProjectController::MidiRecorderTake> ProjectController::getMidiRecorderTakeHistory (NodeId id) const
{
    std::vector<MidiRecorderTake> result;

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiRecorder)
        return result;

    if (auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (graphModel.getLiveProcessor (id)))
        for (const auto& take : midiRecorder->getTakeHistory())
            result.push_back ({ take.lengthBeats, static_cast<int> (take.notes.size()),
                                 static_cast<juce::int64> (take.recordedAt.toMilliseconds()) });

    return result;
}

NodeId ProjectController::createPianoRollFromMidiRecorderTake (NodeId id, int takeIndex)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiRecorder)
        return invalidNodeId;

    auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (graphModel.getLiveProcessor (id));
    if (midiRecorder == nullptr)
        return invalidNodeId;

    const auto history = midiRecorder->getTakeHistory();
    if (takeIndex < 0 || takeIndex >= static_cast<int> (history.size()))
        return invalidNodeId;

    const auto& take = history[(size_t) takeIndex];

    // Lands just right of the recorder, inside the same group, so the new
    // roll is visible without hunting for it. Same atomic one-undo-step
    // shape createPianoRollFromMidi uses for a dropped MIDI file.
    const NodeId newId = nextNodeId++;
    auto descriptor = buildDescriptor (NodeKind::PianoRoll, newId,
                                       desc->canvasPosition + juce::Point<float> (280.0f, 0.0f));
    descriptor.parentGroupId = desc->parentGroupId;
    descriptor.name = "Take " + juce::String (takeIndex + 1);
    descriptor.midiNotes = take.notes;
    descriptor.patternLengthBeats = take.lengthBeats;

    graphModel.addNode (descriptor);
    projectState.addNode (descriptor);
    return newId;
}

bool ProjectController::exportMidiRecorderTake (NodeId id, int takeIndex, const juce::File& destination)
{
    lastMidiRecorderExportError.clear();

    const auto* desc = graphModel.getNodeDescriptor (id);
    if (desc == nullptr || desc->kind != NodeKind::MidiRecorder)
    {
        lastMidiRecorderExportError = "not a MidiRecorder node";
        return false;
    }

    auto* midiRecorder = dynamic_cast<MidiRecorderProcessor*> (graphModel.getLiveProcessor (id));
    if (midiRecorder == nullptr)
    {
        lastMidiRecorderExportError = "MidiRecorder node has no live processor";
        return false;
    }

    const auto history = midiRecorder->getTakeHistory();
    if (takeIndex < 0 || takeIndex >= static_cast<int> (history.size()))
    {
        lastMidiRecorderExportError = "take index out of range";
        return false;
    }

    const auto& take = history[(size_t) takeIndex];

    // Reuses MidiFileIO's existing generic codec, already exercised by
    // PianoRoll's own import/export — no new MIDI-file-format code needed.
    if (! writePatternToMidiFile (destination, take.notes, take.lengthBeats, getTempo(), arrangement.beatsPerBar, arrangement.beatUnit))
    {
        lastMidiRecorderExportError = "failed to write MIDI file: " + destination.getFullPathName();
        return false;
    }

    return true;
}

} // namespace loom
