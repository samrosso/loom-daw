#include "NodeKindTraits.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// §4.2. Not in the UI palette yet: M4's acceptance criteria are
// entirely unit-test-level (cycle rejection/acceptance,
// GraphModel/NodeProcessorTests), unlike M3's Output. GraphModel::
// addLiveFeedbackDelayNode already backs this kind fully, so a
// future palette entry is just this ports declaration plus a bridge
// string mapping.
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
        .buildDescriptor = &buildFeedbackDelay,
        .breaksFeedbackCycle = true,
    };
    return traits;
}

} // namespace loom
