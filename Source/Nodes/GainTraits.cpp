#include "NodeKindTraits.h"
#include "GainProcessor.h"

namespace loom
{

namespace
{
void buildGain (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ 1, "Gain", 0.0f, { GainProcessor::gainRange.minDb, GainProcessor::gainRange.maxDb }, true });
}
} // namespace

const NodeKindTraits& gainTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Gain,
        .wireName = "gain",
        .buildDescriptor = &buildGain,
        .createProcessor = &makeNodeProcessor<GainProcessor>,
    };
    return traits;
}

} // namespace loom
