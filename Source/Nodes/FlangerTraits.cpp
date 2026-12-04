#include "NodeKindTraits.h"
#include "FlangerProcessor.h"

namespace loom
{

namespace
{
using F = FlangerProcessor;

// Audio In -> Audio Out, plain params only. Same Sync/Rate pair as
// Phaser (see PhaserTraits.cpp); ui/src/nodes/ModFxNode.tsx draws both.
void buildFlanger (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ F::syncParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ F::rateHzParamId, "Rate", 0.2f, { 0.01f, 10.0f }, true });
    d.params.push_back ({ F::rateBeatsParamId, "Rate", 8.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
    d.params.push_back ({ F::depthParamId, "Depth", 0.6f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ F::delayParamId, "Delay", 1.0f, { F::minDelayMs, F::maxDelayMs }, true });
    d.params.push_back ({ F::feedbackParamId, "Feedback", 0.5f, { -F::maxFeedback, F::maxFeedback }, true });
    d.params.push_back ({ F::stereoParamId, "Stereo", 0.25f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ F::mixParamId, "Mix", 0.5f, { 0.0f, 1.0f }, true });
}
} // namespace

const NodeKindTraits& flangerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Flanger,
        .wireName = "flanger",
        .buildDescriptor = &buildFlanger,
        .createProcessor = &makeNodeProcessor<FlangerProcessor>,
    };
    return traits;
}

} // namespace loom
