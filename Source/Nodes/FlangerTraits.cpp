#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "FlangerProcessor.h"

namespace loom
{

namespace
{
using F = FlangerProcessor;

// Same Sync/Rate pair as Phaser. See ModFxNode.tsx.
void buildFlanger (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ F::syncParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ F::rateHzParamId, "Rate", 0.2f, { minModRateHz, 10.0f }, true });
    d.params.push_back ({ F::rateBeatsParamId, "Rate", 8.0f, { 0.25f, maxModLengthBeats }, true, std::nullopt, false });
    d.params.push_back ({ F::depthParamId, "Depth", 0.6f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ F::delayParamId, "Delay", 1.0f, { F::minDelayMs, F::maxDelayMs }, true });
    d.params.push_back ({ F::feedbackParamId, "Feedback", 0.5f, { -F::maxFeedback, F::maxFeedback }, true });
    d.params.push_back ({ F::stereoParamId, "Stereo", 0.25f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ F::mixParamId, "Mix", 0.5f, { 0.0f, 1.0f }, true });
}

void loadFlanger (NodeDescriptor& d, const juce::ValueTree&)
{
    widenModRateParams (d, F::rateHzParamId, F::rateBeatsParamId);
}
} // namespace

const NodeKindTraits& flangerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Flanger,
        .wireName = "flanger",
        .buildDescriptor = &buildFlanger,
        .createProcessor = &makeNodeProcessor<FlangerProcessor>,
        .loadState = &loadFlanger,
    };
    return traits;
}

} // namespace loom
