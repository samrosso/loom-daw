#include "NodeKindTraits.h"
#include "ParametricEqProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// 8-band parametric EQ — see ParametricEqProcessor.h. Six params per
// band at ParametricEqProcessor::bandParamId (band, field), named
// "Band N <Field>" so a MIDI mapping or automation lane reads
// unambiguously; ParametricEqNode.tsx shows the short field name.
// On/Type/Slope are stepped. Type's range (0..5) and Slope's (0..2)
// follow BandType/Slope's declaration order, which
// STEPPED_OPTION_LABELS["parametricEq"] must match. Freq and Q pick
// up a log taper from isLogarithmicParamName's "freq"/"q" keywords.
void buildParametricEq (NodeDescriptor& d)
{
    using Eq = ParametricEqProcessor;
    using Field = Eq::BandField;
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ Eq::outputGainParamId, "Output Gain", 0.0f, { Eq::outputGainRange.minDb, Eq::outputGainRange.maxDb }, true });
    // See ParametricEqProcessor.h's Auto Gain DESIGN NOTE.
    d.params.push_back (Eq::makeAutoGainParam());
    for (int b = 0; b < Eq::numBands; ++b)
    {
        const auto& def = Eq::bandDefaults[(size_t) b];
        const auto prefix = "Band " + juce::String (b + 1) + " ";
        d.params.push_back ({ Eq::bandParamId (b, Field::On), prefix + "On", def.on ? 1.0f : 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
        d.params.push_back ({ Eq::bandParamId (b, Field::Type), prefix + "Type", (float) def.type,
                               { 0.0f, (float) Eq::numBandTypes - 1.0f }, true, std::nullopt, true });
        d.params.push_back ({ Eq::bandParamId (b, Field::Freq), prefix + "Freq", def.freq, { Eq::minFreq, Eq::maxFreq }, true });
        d.params.push_back ({ Eq::bandParamId (b, Field::Gain), prefix + "Gain", 0.0f, { Eq::minGainDb, Eq::maxGainDb }, true });
        d.params.push_back ({ Eq::bandParamId (b, Field::Q), prefix + "Q", def.q, { Eq::minQ, Eq::maxQ }, true });
        d.params.push_back ({ Eq::bandParamId (b, Field::Slope), prefix + "Slope", (float) def.slope, { 0.0f, 2.0f }, true, std::nullopt, true });
    }
}

void pollParametricEq (const NodePollContext& ctx)
{
    if (auto* eq = dynamic_cast<ParametricEqProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        ParametricEqSpectrumChange change;
        change.nodeId = ctx.id;
        eq->copySpectrumBands (change.bands.data());
        ctx.snapshot.parametricEqSpectrumChanges.push_back (change);
    }
}
} // namespace

const NodeKindTraits& parametricEqTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::ParametricEq,
        .wireName = "parametricEq",
        .buildDescriptor = &buildParametricEq,
        .createProcessor = &makeNodeProcessor<ParametricEqProcessor>,
        .pollState = &pollParametricEq,
    };
    return traits;
}

} // namespace loom
