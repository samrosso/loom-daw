#include "NodeKindTraits.h"
#include "RecorderProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Passthrough, so others can chain off Audio Out.
// Bit Depth is read once per take.
void buildRecorder (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ RecorderProcessor::armParamId, "Arm", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ RecorderProcessor::monitorParamId, "Monitor", 1.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ RecorderProcessor::inputGainParamId, "Input Gain", 0.0f, { RecorderProcessor::inputGainRange.minDb, RecorderProcessor::inputGainRange.maxDb }, true });
    d.params.push_back ({ RecorderProcessor::bitDepthParamId, "Bit Depth", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
}

// Passive: record side effects live in ProjectController.
void pollRecorder (const NodePollContext& ctx)
{
    if (auto* recorder = dynamic_cast<RecorderProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.recorderStates.push_back ({ ctx.id, recorder->isArmed(), recorder->isRecording(),
                                                 recorder->getElapsedRecordSeconds(), recorder->getPeakLevel(),
                                                 recorder->getRmsLevel(), recorder->getWaveformBucketCount(),
                                                 recorder->getWaveformGeneration(), recorder->isWaitingForBar() });
}
} // namespace

const NodeKindTraits& recorderTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Recorder,
        .wireName = "recorder",
        .buildDescriptor = &buildRecorder,
        .createProcessor = &makeNodeProcessor<RecorderProcessor>,
        .pollState = &pollRecorder,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

} // namespace loom
