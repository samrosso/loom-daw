#include "NodeKindTraits.h"
#include "FilterProcessor.h"
#include "LfoProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// M11 nodes: multi-mode resonant filter, see FilterProcessor.h.
// Mode's range (0..5) covers Low/High/Band-pass plus Low-shelf/
// High-shelf/Peak, in FilterProcessor::Mode's declaration order;
// ui/src/nodes/FilterNode.tsx's STEPPED_OPTION_LABELS["filter"]["Mode"]
// list must match. Gain (dB) is only audible on the three shelf/peak
// modes (ignored for Low/High/Band-pass) but always declared, same
// "always a real param, frontend decides when to show it" precedent
// as LfoProcessor's rateHzParamId/syncDivisionParamId pair. Slope's
// range (0..2) covers 6/12/24 dB/oct, in FilterProcessor::Slope's
// declaration order; STEPPED_OPTION_LABELS["filter"]["Slope"] must
// match. Only meaningful for Low/High/Band-pass (ignored for the
// shelf/peak modes); its default (1 = 12dB/oct) reproduces this
// node's exact pre-Slope behaviour on Low/High-pass, NOT on
// Band-pass, see FilterProcessor.h's Slope DESIGN NOTE.
void buildFilter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ FilterProcessor::cutoffParamId, "Cutoff", 1000.0f, { 20.0f, 20000.0f }, true });
    d.params.push_back ({ FilterProcessor::resonanceParamId, "Resonance", 0.7071f, { 0.1f, 10.0f }, true });
    d.params.push_back ({ FilterProcessor::modeParamId, "Mode", 0.0f, { 0.0f, 5.0f }, true, std::nullopt, true });
    d.params.push_back ({ FilterProcessor::gainParamId, "Gain", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ FilterProcessor::slopeParamId, "Slope", 1.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    // See FilterProcessor.h's Auto Gain DESIGN NOTE.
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
