#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "SamplerProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// M10 polish: a MIDI-triggered instrument, same shape a hosted synth
// plugin would have (one MIDI In, one Audio Out, no audio input),
// see SamplerProcessor.h. Spawns with no sample loaded (empty
// samplePath); the user picks a file afterward via loadSample(),
// same "spawns empty, filled in later" flow as the Plugin palette
// entry.
void buildSampler (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ SamplerProcessor::gainParamId, "Gain", -2.0f, { SamplerProcessor::gainRange.minDb, SamplerProcessor::gainRange.maxDb }, true });
    d.params.push_back ({ SamplerProcessor::panParamId, "Pan", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ SamplerProcessor::attackParamId, "Attack", 10.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ SamplerProcessor::decayParamId, "Decay", 100.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ SamplerProcessor::sustainParamId, "Sustain", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ SamplerProcessor::releaseParamId, "Release", 50.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ SamplerProcessor::tuneParamId, "Tune", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ SamplerProcessor::startParamId, "Start", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ SamplerProcessor::endParamId, "End", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ SamplerProcessor::loopParamId, "Loop", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ SamplerProcessor::oneShotParamId, "One-Shot", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    for (auto& p : SamplerProcessor::makeAddedParams())
        d.params.push_back (p);
}

void pollSampler (const NodePollContext& ctx)
{
    if (auto* sampler = dynamic_cast<SamplerProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.samplerPlaybackChanges.push_back ({ ctx.id, sampler->getCurrentPlaybackFraction() });
}

void writeSamplerBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeSampleBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& samplerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Sampler,
        .wireName = "sampler",
        .buildDescriptor = &buildSampler,
        .createProcessor = &makeNodeProcessor<SamplerProcessor>,
        .pollState = &pollSampler,
        .saveState = &saveSampleState,
        .loadState = &loadSampleState,
        .writeBridgeState = &writeSamplerBridge,
        .holdsSample = true,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
