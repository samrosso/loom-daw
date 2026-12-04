#include "NodeKindTraits.h"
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
} // namespace

const NodeKindTraits& chorusTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Chorus,
        .wireName = "chorus",
        .buildDescriptor = &buildChorus,
        .createProcessor = &makeNodeProcessor<ChorusProcessor>,
    };
    return traits;
}

} // namespace loom
