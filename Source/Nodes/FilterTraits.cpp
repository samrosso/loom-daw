#include "NodeKindTraits.h"
#include "FilterProcessor.h"
#include "LfoProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Mode and Slope order must match FilterNode.tsx labels.
// Gain applies to shelf/peak, Slope to the others.
void buildFilter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ FilterProcessor::cutoffParamId, "Cutoff", 1000.0f, { 20.0f, 20000.0f }, true });
    d.params.push_back ({ FilterProcessor::resonanceParamId, "Resonance", 0.7071f, { 0.1f, 10.0f }, true });
    d.params.push_back ({ FilterProcessor::modeParamId, "Mode", 0.0f, { 0.0f, 5.0f }, true, std::nullopt, true });
    d.params.push_back ({ FilterProcessor::gainParamId, "Gain", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ FilterProcessor::slopeParamId, "Slope", 1.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    // See FilterProcessor.h's Auto Gain note.
    d.params.push_back (FilterProcessor::makeAutoGainParam());
}

void pollFilter (const NodePollContext& ctx)
{
    if (auto* filter = dynamic_cast<FilterProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
    {
        FilterSpectrumChange change;
        change.nodeId = ctx.id;
        filter->copyInputSpectrumBands (change.inputBands.data());
        filter->copyOutputSpectrumBands (change.outputBands.data());
        ctx.snapshot.filterSpectrumChanges.push_back (change);
    }
}
} // namespace

const NodeKindTraits& filterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Filter,
        .wireName = "filter",
        .buildDescriptor = &buildFilter,
        .createProcessor = &makeNodeProcessor<FilterProcessor>,
        .pollState = &pollFilter,
    };
    return traits;
}

} // namespace loom
