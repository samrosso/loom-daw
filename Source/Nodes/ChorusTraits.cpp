#include "NodeKindTraits.h"
#include "ChorusProcessor.h"

namespace loom
{

namespace
{
// Audio In -> Audio Out, plain params only, from ChorusProcessor::makeParams
// in id order. The M11 params keep ids 1..4, so Sync and the synced Rate
// sit at 5 and 6, not at 1 and 3 like Phaser/Flanger;
// ui/src/nodes/ModFxNode.tsx maps the ids per kind and orders the knobs.
// ProjectState::migrateLegacyParams appends 5..8 to an older save.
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
