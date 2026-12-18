#include "NodeKindTraits.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// Not in the UI palette yet.
void buildFeedbackDelay (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
}
} // namespace

const NodeKindTraits& feedbackDelayTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::FeedbackDelay,
        .wireName = "feedbackDelay",
        .creatableByName = false,
        .buildDescriptor = &buildFeedbackDelay,
        .breaksFeedbackCycle = true,
    };
    return traits;
}

} // namespace loom
