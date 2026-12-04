#include "NodeKindTraits.h"
#include "StereoSplitterProcessor.h"

namespace loom
{

namespace
{
// Stereo in -> independent Left/Right mono outs — see
// StereoSplitterProcessor.h. Pure channel routing, no params.
void buildStereoSplitter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Left Out", PortKind::Audio, PortDirection::Out, 1 });
    d.ports.push_back ({ 3, "Right Out", PortKind::Audio, PortDirection::Out, 1 });
}
} // namespace

const NodeKindTraits& stereoSplitterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::StereoSplitter,
        .wireName = "stereosplitter",
        .buildDescriptor = &buildStereoSplitter,
        .createProcessor = &makeNodeProcessor<StereoSplitterProcessor>,
    };
    return traits;
}

} // namespace loom
