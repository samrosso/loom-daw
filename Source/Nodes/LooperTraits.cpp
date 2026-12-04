#include "NodeKindTraits.h"
#include "LooperProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// Looper node, see LooperProcessor.h. Level and Feedback are continuous
// and modulatable; Mode and Thru are stepped choices. Length is a beat
// count, 0 for Auto, picked with the UI's Bars.Beat.16th field, and live
// on a Sync loop that is already playing. The four
// action params are stepped, never shown as knobs, and always rest at 0:
// they exist so MIDI Learn can target Record, Play/Stop, Undo and Clear,
// and ProjectController::previewParam releases each press straight back.
void buildLooper (NodeDescriptor& d)
{
    using P = LooperProcessor;

    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ 3, "Trigger In", PortKind::Midi, PortDirection::In, 0 });

    d.params.push_back ({ P::modeParamId, "Mode", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::lengthParamId, "Length", 0.0f, { 0.0f, (float) P::maxLengthBeats }, true });
    d.params.push_back ({ P::levelParamId, "Level", 0.0f, { P::levelRange.minDb, P::levelRange.maxDb }, true });
    d.params.push_back ({ P::feedbackParamId, "Feedback", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ P::thruParamId, "Thru", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::recordActionParamId, "Record", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true });
    d.params.push_back ({ P::playActionParamId, "Play/Stop", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true });
    d.params.push_back ({ P::undoActionParamId, "Undo", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true });
    d.params.push_back ({ P::clearActionParamId, "Clear", 0.0f, { 0.0f, 1.0f }, false, std::nullopt, true });
}

// An action param must never load at 1: the generic param restore would
// replay it as a press the moment the node goes live.
void loadLooper (NodeDescriptor& d, const juce::ValueTree&)
{
    for (auto& p : d.params)
        if (LooperProcessor::isActionParam (p.id))
            p.defaultValue = 0.0f;
}

void pollLooper (const NodePollContext& ctx)
{
    const auto* looper = dynamic_cast<const LooperProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (looper == nullptr)
        return;

    ctx.snapshot.looperStates.push_back ({ ctx.id, static_cast<int> (looper->getState()),
                                           looper->getPositionFraction(), looper->getLengthSeconds(),
                                           looper->getLengthBeats(), looper->canUndo(), looper->canRedo(),
                                           looper->isSyncedLoop(), looper->isStopPending(),
                                           looper->getTargetBeats() });
}
} // namespace

const NodeKindTraits& looperTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Looper,
        .wireName = "looper",
        .buildDescriptor = &buildLooper,
        .createProcessor = &makeNodeProcessor<LooperProcessor>,
        .pollState = &pollLooper,
        .loadState = &loadLooper,
    };
    return traits;
}

} // namespace loom
