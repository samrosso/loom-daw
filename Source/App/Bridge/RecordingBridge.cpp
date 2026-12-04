#include "RecordingBridge.h"
#include "BridgeArgs.h"

namespace loom
{

using namespace bridge;

void RecordingBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("armRecordAtNextBar", this, &RecordingBridge::handleArmRecordAtNextBar);
    r.add ("setMuteAtNextBar", this, &RecordingBridge::handleSetMuteAtNextBar);
    r.add ("getRecorderWaveform", this, &RecordingBridge::handleGetRecorderWaveform);
    r.add ("getRecorderTakeHistory", this, &RecordingBridge::handleGetRecorderTakeHistory);
    r.add ("exportRecorderTake", this, &RecordingBridge::handleExportRecorderTake);
    r.add ("getMidiRecorderTakeHistory", this, &RecordingBridge::handleGetMidiRecorderTakeHistory);
    r.add ("createPianoRollFromMidiRecorderTake", this, &RecordingBridge::handleCreatePianoRollFromMidiRecorderTake);
    r.add ("exportMidiRecorderTake", this, &RecordingBridge::handleExportMidiRecorderTake);
    r.add ("getResamplerWaveform", this, &RecordingBridge::handleGetResamplerWaveform);
    r.add ("getResamplerSectionWaveform", this, &RecordingBridge::handleGetResamplerSectionWaveform);
    r.add ("getResamplerAutoStartOffset", this, &RecordingBridge::handleGetResamplerAutoStartOffset);
    r.add ("setResamplerSection", this, &RecordingBridge::handleSetResamplerSection);
    r.add ("deleteResamplerSection", this, &RecordingBridge::handleDeleteResamplerSection);
    r.add ("renameResamplerSection", this, &RecordingBridge::handleRenameResamplerSection);
    r.add ("triggerResamplerPlayback", this, &RecordingBridge::handleTriggerResamplerPlayback);
    r.add ("convertResamplerToSampler", this, &RecordingBridge::handleConvertResamplerToSampler);
    r.add ("exportResamplerSection", this, &RecordingBridge::handleExportResamplerSection);
}

juce::var RecordingBridge::handleArmRecordAtNextBar (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    return juce::var (controller.armRecordAtNextBar (nodeId, paramId));
}

juce::var RecordingBridge::handleSetMuteAtNextBar (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    return juce::var (controller.setMuteAtNextBar (nodeId, paramId, static_cast<bool> (args[2])));
}

juce::var RecordingBridge::handleGetRecorderWaveform (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto sinceCount = static_cast<int> (static_cast<int64_t> (args[1]));
    const auto delta = controller.getRecorderWaveform (nodeId, sinceCount);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", delta.ok);
    obj->setProperty ("count", delta.count);
    obj->setProperty ("generation", delta.generation);

    juce::Array<juce::var> minPeaks;
    juce::Array<juce::var> maxPeaks;
    for (auto v : delta.minPeaks) minPeaks.add (juce::var (static_cast<double> (v)));
    for (auto v : delta.maxPeaks) maxPeaks.add (juce::var (static_cast<double> (v)));
    obj->setProperty ("minPeaks", minPeaks);
    obj->setProperty ("maxPeaks", maxPeaks);

    return juce::var (obj);
}

juce::var RecordingBridge::handleGetRecorderTakeHistory (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (juce::Array<juce::var>());   // RecorderTake[], as typed in bridge.ts

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    juce::Array<juce::var> takes;
    for (const auto& take : controller.getRecorderTakeHistory (nodeId))
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("fileName", take.fileName);
        obj->setProperty ("durationSeconds", take.durationSeconds);
        obj->setProperty ("sizeBytes", static_cast<int64_t> (take.sizeBytes));
        obj->setProperty ("recordedAtMs", static_cast<int64_t> (take.recordedAtMs));
        obj->setProperty ("bitDepth", take.bitDepth);
        takes.add (juce::var (obj));
    }

    return juce::var (takes);
}

void RecordingBridge::handleExportRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 2))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto takeIndex = static_cast<int> (static_cast<int64_t> (args[1]));

    const auto takes = controller.getRecorderTakeHistory (nodeId);
    const juce::String suggestedName = (takeIndex >= 0 && takeIndex < (int) takes.size())
        ? takes[(size_t) takeIndex].fileName : juce::String ("Take.wav");

    recorderExportChooser = std::make_unique<juce::FileChooser> ("Export take...",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (suggestedName), "*.wav");

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    recorderExportChooser->launchAsync (chooserFlags, [this, nodeId, takeIndex, complete] (const juce::FileChooser& fc)
    {
        auto file = fc.getResult();

        if (file == juce::File{})
        {
            complete (juce::var (false));
            return;
        }

        if (! file.hasFileExtension ("wav"))
            file = file.withFileExtension ("wav");

        complete (juce::var (controller.exportRecorderTake (nodeId, takeIndex, file)));
    });
}

juce::var RecordingBridge::handleGetMidiRecorderTakeHistory (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (juce::Array<juce::var>());   // MidiRecorderTake[], as typed in bridge.ts

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    juce::Array<juce::var> takes;
    for (const auto& take : controller.getMidiRecorderTakeHistory (nodeId))
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("lengthBeats", take.lengthBeats);
        obj->setProperty ("noteCount", take.noteCount);
        obj->setProperty ("recordedAtMs", static_cast<int64_t> (take.recordedAtMs));
        takes.add (juce::var (obj));
    }

    return juce::var (takes);
}

juce::var RecordingBridge::handleCreatePianoRollFromMidiRecorderTake (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (0);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto takeIndex = static_cast<int> (static_cast<int64_t> (args[1]));

    // Same graph-delta-plus-newNodeId reply handleAddPianoRollFromMidi gives.
    const auto before = snapshotGraphTopology();
    const auto newId = controller.createPianoRollFromMidiRecorderTake (nodeId, takeIndex);
    if (newId == invalidNodeId)
        return juce::var (0);

    auto delta = graphDeltaToVar (before);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (newId));
    return delta;
}

void RecordingBridge::handleExportMidiRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 2))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto takeIndex = static_cast<int> (static_cast<int64_t> (args[1]));

    const juce::String suggestedName = "Take " + juce::String (takeIndex + 1) + ".mid";

    midiRecorderExportChooser = std::make_unique<juce::FileChooser> ("Export take...",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (suggestedName), "*.mid");

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    midiRecorderExportChooser->launchAsync (chooserFlags, [this, nodeId, takeIndex, complete] (const juce::FileChooser& fc)
    {
        auto file = fc.getResult();

        if (file == juce::File{})
        {
            complete (juce::var (false));
            return;
        }

        if (! file.hasFileExtension ("mid"))
            file = file.withFileExtension ("mid");

        complete (juce::var (controller.exportMidiRecorderTake (nodeId, takeIndex, file)));
    });
}

juce::var RecordingBridge::handleGetResamplerWaveform (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto sinceCount = static_cast<int> (static_cast<int64_t> (args[1]));
    const auto delta = controller.getResamplerWaveform (nodeId, sinceCount);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", delta.ok);
    obj->setProperty ("count", delta.count);
    obj->setProperty ("generation", delta.generation);

    juce::Array<juce::var> minPeaks;
    juce::Array<juce::var> maxPeaks;
    for (auto v : delta.minPeaks) minPeaks.add (juce::var (static_cast<double> (v)));
    for (auto v : delta.maxPeaks) maxPeaks.add (juce::var (static_cast<double> (v)));
    obj->setProperty ("minPeaks", minPeaks);
    obj->setProperty ("maxPeaks", maxPeaks);

    return juce::var (obj);
}

juce::var RecordingBridge::handleGetResamplerSectionWaveform (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto index = static_cast<int> (static_cast<int64_t> (args[1]));
    const auto buckets = static_cast<int> (static_cast<int64_t> (args[2]));
    const auto window = controller.getResamplerSectionWaveform (nodeId, index, buckets);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", window.ok);
    obj->setProperty ("durationSeconds", window.durationSeconds);
    obj->setProperty ("windowStartSeconds", window.windowStartSeconds);
    obj->setProperty ("windowEndSeconds", window.windowEndSeconds);

    juce::Array<juce::var> minPeaks;
    juce::Array<juce::var> maxPeaks;
    for (auto v : window.minPeaks) minPeaks.add (juce::var (static_cast<double> (v)));
    for (auto v : window.maxPeaks) maxPeaks.add (juce::var (static_cast<double> (v)));
    obj->setProperty ("minPeaks", minPeaks);
    obj->setProperty ("maxPeaks", maxPeaks);

    return juce::var (obj);
}

juce::var RecordingBridge::handleGetResamplerAutoStartOffset (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (0.0);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.getResamplerAutoStartOffsetMs (nodeId));
}

juce::var RecordingBridge::handleSetResamplerSection (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto index = static_cast<int> (static_cast<int64_t> (args[1]));
    // Node patch: sections, selection and the Section knob live on this node.
    const auto before = snapshotGraphTopology();
    if (! controller.setResamplerSection (nodeId, index))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var RecordingBridge::handleDeleteResamplerSection (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto index = static_cast<int> (static_cast<int64_t> (args[1]));
    const auto before = snapshotGraphTopology();
    if (! controller.deleteResamplerSection (nodeId, index))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var RecordingBridge::handleRenameResamplerSection (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto index = static_cast<int> (static_cast<int64_t> (args[1]));
    return juce::var (controller.renameResamplerSection (nodeId, index, args[2].toString()));
}

juce::var RecordingBridge::handleTriggerResamplerPlayback (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var();

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    controller.triggerResamplerPlayback (nodeId, static_cast<bool> (args[1]));
    return juce::var();
}

juce::var RecordingBridge::handleConvertResamplerToSampler (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (static_cast<int64_t> (invalidNodeId));

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const bool replace = static_cast<bool> (args[1]);

    // A small fixed offset so the new Sampler doesn't land on top of the
    // Resampler it came from. Same idea as duplicateNode's offset parameter,
    // just a constant here since this bridge call has no drag gesture to
    // derive one from.
    const juce::Point<float> offset { 48.0f, 48.0f };
    // Same delta-plus-newNodeId shape as handleAddNode. The delta covers
    // replace mode too: the Resampler lands in removedNodeIds, its old edges
    // in removedEdgeIds, and the ones rewired onto the new Sampler in
    // addedEdges. Bare `0` on failure, same as before.
    const auto [sampleRate, blockSize] = currentDeviceRateAndBlockSize (deviceManager);
    // Replace mode removes the Resampler, dropping any mirror knob it
    // exposed on its ancestor Groups: those come back in updatedNodes.
    const auto ancestors = replace ? graphwire::ancestorGroupIds (controller, nodeId) : std::vector<NodeId>{};
    const auto before = snapshotGraphTopology();
    const auto newId = controller.convertResamplerToSampler (nodeId, replace, offset, sampleRate, blockSize);
    if (newId == invalidNodeId)
        return juce::var (0);

    auto delta = graphDeltaToVar (before, ancestors);
    if (auto* obj = delta.getDynamicObject())
        obj->setProperty ("newNodeId", static_cast<int64_t> (newId));
    return delta;
}

void RecordingBridge::handleExportResamplerSection (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 2))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto index = static_cast<int> (static_cast<int64_t> (args[1]));

    juce::String suggestedName = "Resample.wav";
    if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId);
        desc != nullptr && index >= 0 && index < (int) desc->resamplerSections.size())
    {
        suggestedName = juce::File (desc->resamplerSections[(size_t) index].samplePath).getFileName();
        if (suggestedName.isEmpty())
            suggestedName = "Resample.wav";
    }

    resamplerExportChooser = std::make_unique<juce::FileChooser> ("Export section...",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (suggestedName), "*.wav");

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    resamplerExportChooser->launchAsync (chooserFlags, [this, nodeId, index, complete] (const juce::FileChooser& fc)
    {
        auto file = fc.getResult();

        if (file == juce::File{})
        {
            complete (juce::var (false));
            return;
        }

        if (! file.hasFileExtension ("wav"))
            file = file.withFileExtension ("wav");

        complete (juce::var (controller.exportResamplerSection (nodeId, index, file)));
    });
}

} // namespace loom
