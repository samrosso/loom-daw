#include "NodeKindTraits.h"
#include "VocoderProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Channel vocoder, see VocoderProcessor.h. Carrier In is bus 0 and
// Modulator bus 1, so the ports keep that order. Carrier and Bands are
// stepped; STEPPED_OPTION_LABELS["vocoder"] must match
// VocoderProcessor::Carrier and bandCountOptions. Low/High Freq get a log
// taper from their names.
void buildVocoder (NodeDescriptor& d)
{
    using V = VocoderProcessor;
    d.ports.push_back ({ 1, "Carrier In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Modulator", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 3, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ V::carrierParamId, "Carrier", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.params.push_back ({ V::pitchParamId, "Pitch", 45.0f, { 24.0f, 84.0f }, true });
    d.params.push_back ({ V::bandsParamId, "Bands", (float) V::defaultBandsIndex, { 0.0f, (float) V::bandCountOptions.size() - 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ V::lowFreqParamId, "Low Freq", 100.0f, { 50.0f, 1000.0f }, true });
    d.params.push_back ({ V::highFreqParamId, "High Freq", 8000.0f, { 1000.0f, 16000.0f }, true });
    d.params.push_back ({ V::widthParamId, "Width", 1.0f, { 0.25f, 2.0f }, true });
    d.params.push_back ({ V::formantParamId, "Formant", 0.0f, { -12.0f, 12.0f }, true });
    d.params.push_back ({ V::attackParamId, "Attack", 5.0f, { 0.1f, 100.0f }, true });
    d.params.push_back ({ V::releaseParamId, "Release", 60.0f, { 1.0f, 1000.0f }, true });
    d.params.push_back ({ V::sibilanceParamId, "Sibilance", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ V::freezeParamId, "Freeze", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ V::mixParamId, "Mix", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ V::outputGainParamId, "Output Gain", 0.0f, { -24.0f, 24.0f }, true });
}

void pollVocoder (const NodePollContext& ctx)
{
    if (auto* vocoder = dynamic_cast<VocoderProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        VocoderBandChange change;
        change.nodeId = ctx.id;
        change.bandCount = vocoder->getBandLevels (change.levels.data());
        ctx.snapshot.vocoderBandChanges.push_back (change);
    }
}
} // namespace

const NodeKindTraits& vocoderTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Vocoder,
        .wireName = "vocoder",
        .buildDescriptor = &buildVocoder,
        .createProcessor = &makeNodeProcessor<VocoderProcessor>,
        .pollState = &pollVocoder,
    };
    return traits;
}

} // namespace loom
