#include "NodeKindTraits.h"
#include "FadeProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// Equal-power crossfader, see FadeProcessor.h.
// Balance is bipolar, so never logarithmic.
void buildFade (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In,  2 });
    d.ports.push_back ({ 2, "Audio In 2", PortKind::Audio, PortDirection::In,  2 });
    d.ports.push_back ({ 3, "Audio Out",  PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ 1, "Balance", 0.0f, { -1.0f, 1.0f }, true });
}
} // namespace

const NodeKindTraits& fadeTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Fade,
        .wireName = "fade",
        .buildDescriptor = &buildFade,
        .createProcessor = &makeNodeProcessor<FadeProcessor>,
    };
    return traits;
}

} // namespace loom
