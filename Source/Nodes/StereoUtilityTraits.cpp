#include "NodeKindTraits.h"
#include "StereoUtilityProcessor.h"
#include "NodeStateSnapshot.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// M11 nodes: mid/side width + invert + trim, see StereoUtilityProcessor.h.
void buildStereoUtility (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ StereoUtilityProcessor::widthParamId, "Width", 1.0f, { 0.0f, 2.0f }, true });
    d.params.push_back ({ StereoUtilityProcessor::invertLParamId, "Invert L", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ StereoUtilityProcessor::invertRParamId, "Invert R", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ StereoUtilityProcessor::trimGainParamId, "Trim Gain", 0.0f, { StereoUtilityProcessor::trimGainRange.minDb, StereoUtilityProcessor::trimGainRange.maxDb }, true });
}

// The goniometer and correlation view's readings; see StereoUtilityChange.
void pollStereoUtility (const NodePollContext& ctx)
{
    if (auto* utility = dynamic_cast<StereoUtilityProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        StereoUtilityChange change { ctx.id, utility->getCorrelation(), utility->getWidth(), {}, {} };
        utility->copyGoniometerPoints (change.gonioX.data(), change.gonioY.data());
        ctx.snapshot.stereoUtilityChanges.push_back (change);
    }
}
} // namespace

const NodeKindTraits& stereoUtilityTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::StereoUtility,
        .wireName = "stereoutility",
        .buildDescriptor = &buildStereoUtility,
        .createProcessor = &makeNodeProcessor<StereoUtilityProcessor>,
        .pollState = &pollStereoUtility,
    };
    return traits;
}

} // namespace loom
