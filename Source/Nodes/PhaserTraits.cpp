#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "PhaserProcessor.h"

namespace loom
{

namespace
{
using P = PhaserProcessor;

// Sync and Rate share a slot, see ModFxNode.tsx.
// Stages labels live in DeviceNode.tsx.
void buildPhaser (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ P::syncParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ P::rateHzParamId, "Rate", 0.5f, { minModRateHz, 10.0f }, true });
    d.params.push_back ({ P::rateBeatsParamId, "Rate", 4.0f, { 0.25f, maxModLengthBeats }, true, std::nullopt, false });
    d.params.push_back ({ P::depthParamId, "Depth", 0.6f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ P::freqParamId, "Freq", 800.0f, { P::minFreqHz, P::maxFreqHz }, true });
    d.params.push_back ({ P::feedbackParamId, "Feedback", 0.4f, { -P::maxFeedback, P::maxFeedback }, true });
    d.params.push_back ({ P::stagesParamId, "Stages", 1.0f, { 0.0f, (float) P::maxStagesIndex }, true, std::nullopt, true });
    d.params.push_back ({ P::stereoParamId, "Stereo", 0.25f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ P::mixParamId, "Mix", 0.5f, { 0.0f, 1.0f }, true });
}

void loadPhaser (NodeDescriptor& d, const juce::ValueTree&)
{
    widenModRateParams (d, P::rateHzParamId, P::rateBeatsParamId);
}
} // namespace

const NodeKindTraits& phaserTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Phaser,
        .wireName = "phaser",
        .buildDescriptor = &buildPhaser,
        .createProcessor = &makeNodeProcessor<PhaserProcessor>,
        .loadState = &loadPhaser,
    };
    return traits;
}

} // namespace loom
