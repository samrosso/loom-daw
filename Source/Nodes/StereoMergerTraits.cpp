#include "NodeKindTraits.h"
#include "StereoMergerProcessor.h"

namespace loom
{

namespace
{
// Independent Left/Right mono ins -> one stereo out — see
// StereoMergerProcessor.h. The mirror image of StereoSplitter; pure
// channel routing, no params.
void buildStereoMerger (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Left In", PortKind::Audio, PortDirection::In, 1 });
    d.ports.push_back ({ 2, "Right In", PortKind::Audio, PortDirection::In, 1 });
    d.ports.push_back ({ 3, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
}
} // namespace

const NodeKindTraits& stereoMergerTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::StereoMerger,
        .wireName = "stereomerger",
        .buildDescriptor = &buildStereoMerger,
        .createProcessor = &makeNodeProcessor<StereoMergerProcessor>,
    };
    return traits;
}

} // namespace loom
