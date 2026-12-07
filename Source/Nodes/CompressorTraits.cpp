#include "NodeKindTraits.h"
#include "CompressorProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// "Audio In" MUST precede "Sidechain In": ranges follow declaration order.
// Detect labels must match CompressorProcessor::DetectionMode order.
void buildCompressor (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Sidechain In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 3, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ CompressorProcessor::thresholdParamId, "Threshold", -18.0f, { -60.0f, 0.0f }, true });
    d.params.push_back ({ CompressorProcessor::ratioParamId, "Ratio", 4.0f, { 1.0f, 20.0f }, true });
    d.params.push_back ({ CompressorProcessor::attackParamId, "Attack", 10.0f, { 0.1f, 200.0f }, true });
    d.params.push_back ({ CompressorProcessor::releaseParamId, "Release", 100.0f, { 1.0f, 1000.0f }, true });
    d.params.push_back ({ CompressorProcessor::makeupGainParamId, "Makeup Gain", 0.0f, { CompressorProcessor::makeupGainRange.minDb, CompressorProcessor::makeupGainRange.maxDb }, true });
    d.params.push_back ({ CompressorProcessor::detectionModeParamId, "Detect", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
}

void pollCompressor (const NodePollContext& ctx)
{
    if (auto* comp = dynamic_cast<CompressorProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.compressorGainReductionChanges.push_back ({ ctx.id, comp->getCurrentGainReductionDb() });
}
} // namespace

const NodeKindTraits& compressorTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Compressor,
        .wireName = "compressor",
        .buildDescriptor = &buildCompressor,
        .createProcessor = &makeNodeProcessor<CompressorProcessor>,
        .pollState = &pollCompressor,
    };
    return traits;
}

} // namespace loom
