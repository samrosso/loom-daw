#include "NodeKindTraits.h"
#include "PanProcessor.h"

namespace loom
{

namespace
{
void buildPan (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ 1, "Pan", 0.0f, { -1.0f, 1.0f }, true });
}
} // namespace

const NodeKindTraits& panTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Pan,
        .wireName = "pan",
        .buildDescriptor = &buildPan,
        .createProcessor = &makeNodeProcessor<PanProcessor>,
    };
    return traits;
}

} // namespace loom
