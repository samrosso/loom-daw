#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "ChorusProcessor.h"

namespace loom
{

namespace
{
// Ids 1..4 are legacy, so Sync sits at 5.
// ModFxNode.tsx maps ids per kind.
// migrateLegacyParams appends 5..8 to old saves.
void buildChorus (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    for (auto& p : ChorusProcessor::makeParams())
        d.params.push_back (p);
}

void loadChorus (NodeDescriptor& d, const juce::ValueTree&)
{
    widenModRateParams (d, ChorusProcessor::rateParamId, ChorusProcessor::rateBeatsParamId);
}
} // namespace

const NodeKindTraits& chorusTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Chorus,
        .wireName = "chorus",
        .buildDescriptor = &buildChorus,
        .createProcessor = &makeNodeProcessor<ChorusProcessor>,
        .loadState = &loadChorus,
    };
    return traits;
}

} // namespace loom
