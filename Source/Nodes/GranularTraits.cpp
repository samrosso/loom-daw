#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "GranularProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Granular synth — see GranularProcessor.h. MIDI In plays voices,
// Audio In feeds the live ring, one stereo Audio Out. Spawns with no
// sample loaded, same "spawns empty" flow as Sampler (loadSample).
// Source, Window and Drone are stepped; their labels live in
// ui/src/nodes/granularShared.ts, in GranularProcessor's enum order.
// Every other param is continuous, so it can be modulated.
void buildGranular (NodeDescriptor& d)
{
    using G = GranularProcessor;
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 3, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ G::gainParamId, "Gain", G::defaultGainDb, { G::gainRange.minDb, G::gainRange.maxDb }, true });
    d.params.push_back ({ G::sourceParamId, "Source", 0.0f, { 0.0f, (float) G::numSources - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ G::positionParamId, "Position", G::defaultPosition, { 0.0f, 1.0f }, true });
    d.params.push_back ({ G::sprayParamId, "Spray", G::defaultSprayMs, { G::minSprayMs, G::maxSprayMs }, true });
    d.params.push_back ({ G::grainSizeParamId, "Grain Size", G::defaultGrainSizeMs, { G::minGrainSizeMs, G::maxGrainSizeMs }, true });
    d.params.push_back ({ G::densityParamId, "Density", G::defaultDensity, { G::minDensity, G::maxDensity }, true });
    d.params.push_back ({ G::pitchParamId, "Pitch", 0.0f, { -G::maxPitch, G::maxPitch }, true });
    d.params.push_back ({ G::pitchSpreadParamId, "Pitch Spread", 0.0f, { 0.0f, G::maxPitchSpread }, true });
    d.params.push_back ({ G::panSpreadParamId, "Pan Spread", G::defaultPanSpread, { 0.0f, 1.0f }, true });
    d.params.push_back ({ G::reverseParamId, "Reverse", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ G::windowParamId, "Window", 0.0f, { 0.0f, (float) G::numWindows - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ G::attackParamId, "Attack", G::defaultAttackMs, { 0.0f, G::maxEnvelopeMs }, true });
    d.params.push_back ({ G::decayParamId, "Decay", G::defaultDecayMs, { 0.0f, G::maxEnvelopeMs }, true });
    d.params.push_back ({ G::sustainParamId, "Sustain", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ G::releaseParamId, "Release", G::defaultReleaseMs, { 0.0f, G::maxReleaseMs }, true });
    d.params.push_back ({ G::droneParamId, "Drone", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
}

void pollGranular (const NodePollContext& ctx)
{
    if (auto* granular = dynamic_cast<GranularProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        GranularChange change { ctx.id, granular->getDisplayState(), {} };
        granular->getLivePeaks (change.livePeaks);
        ctx.snapshot.granularChanges.push_back (change);
    }
}

void writeGranularBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeSampleBridgeState (d, obj);
}
} // namespace

const NodeKindTraits& granularTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Granular,
        .wireName = "granular",
        .buildDescriptor = &buildGranular,
        .createProcessor = &makeNodeProcessor<GranularProcessor>,
        .pollState = &pollGranular,
        .saveState = &saveSampleState,
        .loadState = &loadSampleState,
        .writeBridgeState = &writeGranularBridge,
        .holdsSample = true,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
