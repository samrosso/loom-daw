#include "NodeKindTraits.h"
#include "LimiterProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Lookahead brickwall limiter, see LimiterProcessor.h. Lookahead is
// stepped (whole ms, 0..10) so it can never be modulated: every
// write lands on the message thread, where GraphModel::setParam
// re-reports the node's latency (syncNodeLatency, through the latency
// hooks below). STEPPED_OPTION_LABELS["limiter"]["Lookahead"] holds
// its labels.
void buildLimiter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ LimiterProcessor::inputGainParamId, "Input Gain", 0.0f, { LimiterProcessor::inputGainRange.minDb, LimiterProcessor::inputGainRange.maxDb }, true });
    d.params.push_back ({ LimiterProcessor::ceilingParamId, "Ceiling", -0.3f, { -24.0f, 0.0f }, true });
    d.params.push_back ({ LimiterProcessor::releaseParamId, "Release", 100.0f, { 1.0f, 1000.0f }, true });
    d.params.push_back ({ LimiterProcessor::lookaheadParamId, "Lookahead", 2.0f, { 0.0f, LimiterProcessor::maxLookaheadMs }, true, std::nullopt, true });
}

// Its Lookahead decides its latency, which the graph reads while addNode()
// prepares the node and builds the render sequence. Pushing it before the
// node joins the graph means a loaded or duplicated Limiter reports the
// right latency from the start, with no second rebuild.
std::unique_ptr<juce::AudioProcessor> createLimiter (const NodeDescriptor& d)
{
    auto limiter = std::make_unique<LimiterProcessor>();
    for (const auto& param : d.params)
        if (param.id == LimiterProcessor::lookaheadParamId)
            limiter->setParamValue (param.id, param.defaultValue);
    return limiter;
}

// Lookahead is the only param that moves the reported latency.
bool limiterParamAffectsLatency (uint32_t paramId)
{
    return paramId == LimiterProcessor::lookaheadParamId;
}

bool syncLimiterLatency (juce::AudioProcessor& processor)
{
    auto* limiter = dynamic_cast<LimiterProcessor*> (&processor);
    return limiter != nullptr && limiter->syncLatencyToLookahead();
}

// Shares the Compressor's GR channel: one value per node id, and node ids
// never collide across kinds.
void pollLimiter (const NodePollContext& ctx)
{
    if (auto* limiter = dynamic_cast<LimiterProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.compressorGainReductionChanges.push_back ({ ctx.id, limiter->getCurrentGainReductionDb() });
}
} // namespace

const NodeKindTraits& limiterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Limiter,
        .wireName = "limiter",
        .buildDescriptor = &buildLimiter,
        .createProcessor = &createLimiter,
        .paramAffectsLatency = &limiterParamAffectsLatency,
        .syncLatency = &syncLimiterLatency,
        .pollState = &pollLimiter,
    };
    return traits;
}

} // namespace loom
