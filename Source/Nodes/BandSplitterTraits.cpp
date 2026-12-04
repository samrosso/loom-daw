#include "NodeKindTraits.h"
#include "BandSplitterProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// 3-band splitter, see BandSplitterProcessor.h.
// Output declaration order assigns channel ranges.
void buildBandSplitter (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Low Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ 3, "Mid Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ 4, "High Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ BandSplitterProcessor::lowMidFreqParamId, "Low/Mid Freq", 250.0f, { 20.0f, 2000.0f }, true });
    d.params.push_back ({ BandSplitterProcessor::midHighFreqParamId, "Mid/High Freq", 2500.0f, { 200.0f, 20000.0f }, true });
    d.params.push_back ({ BandSplitterProcessor::slopeParamId, "Slope", 2.0f, { 1.0f, (float) BandSplitterProcessor::maxSlopeOrder }, true });
    d.params.push_back ({ BandSplitterProcessor::lowGainParamId, "Low Gain", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ BandSplitterProcessor::midGainParamId, "Mid Gain", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ BandSplitterProcessor::highGainParamId, "High Gain", 0.0f, { -24.0f, 24.0f }, true });
}
} // namespace

const NodeKindTraits& bandSplitterTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::BandSplitter,
        .wireName = "bandsplitter",
        .buildDescriptor = &buildBandSplitter,
        .createProcessor = &makeNodeProcessor<BandSplitterProcessor>,
    };
    return traits;
}

} // namespace loom
