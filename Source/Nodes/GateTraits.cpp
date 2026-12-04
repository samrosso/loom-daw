#include "NodeKindTraits.h"
#include "GateProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Gate / downward expander, see GateProcessor.h. Same port order
// contract as Compressor just above: Audio In (bus 0) before
// Sidechain (bus 1). Mode is stepped; STEPPED_OPTION_LABELS["gate"]
// ["Mode"] must match GateProcessor::Mode's declaration order.
void buildGate (NodeDescriptor& d)
{
    using G = GateProcessor;
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Sidechain", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 3, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ G::modeParamId, "Mode", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ G::thresholdParamId, "Threshold", -40.0f, { -80.0f, 0.0f }, true });
    d.params.push_back ({ G::rangeParamId, "Range", 80.0f, { 0.0f, 80.0f }, true });
    d.params.push_back ({ G::ratioParamId, "Ratio", 2.0f, { 1.0f, 20.0f }, true });
    d.params.push_back ({ G::attackParamId, "Attack", 1.0f, { 0.1f, 100.0f }, true });
    d.params.push_back ({ G::holdParamId, "Hold", 50.0f, { 0.0f, 500.0f }, true });
    d.params.push_back ({ G::releaseParamId, "Release", 200.0f, { 1.0f, 2000.0f }, true });
    d.params.push_back ({ G::hysteresisParamId, "Hysteresis", 3.0f, { 0.0f, 12.0f }, true });
}

// Shares the Compressor's GR channel, see LimiterTraits.cpp.
void pollGate (const NodePollContext& ctx)
{
    if (auto* gate = dynamic_cast<GateProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.compressorGainReductionChanges.push_back ({ ctx.id, gate->getCurrentGainReductionDb() });
}
} // namespace

const NodeKindTraits& gateTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Gate,
        .wireName = "gate",
        .buildDescriptor = &buildGate,
        .createProcessor = &makeNodeProcessor<GateProcessor>,
        .pollState = &pollGate,
    };
    return traits;
}

} // namespace loom
