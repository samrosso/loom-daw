#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "SaturationProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Multi-mode saturation, see SaturationProcessor.h. "Audio In" (bus 0)
// before "Key In" (bus 1): the same declaration-order contract Compressor's
// sidechain relies on (GraphModel::audioChannelRangeForPort). Every param
// comes from SaturationProcessor::paramSpecs, in id order. Stepped option
// labels live in STEPPED_OPTION_LABELS["saturation"] (DeviceNode.tsx), in
// each enum's declaration order.
void buildSaturation (NodeDescriptor& d)
{
    d.ports.push_back ({ SaturationProcessor::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ SaturationProcessor::keyInPortId, "Key In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ SaturationProcessor::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });

    for (const auto& spec : SaturationProcessor::paramSpecs)
        d.params.push_back ({ spec.id, spec.name, spec.defaultValue, { spec.minValue, spec.maxValue },
                              true, std::nullopt, spec.stepped });

    d.curvePoints = SaturationProcessor::defaultCustomCurve();
}

// The name heuristic catches "Emphasis Freq" only. Tone, Low Keep, Feedback
// Tone and Crush Rate are Hz, Response is ms over two decades: all sweep
// logarithmically. Drive, Emphasis, Gate and the gains are dB, already a
// log scale, so they stay linear (isLogarithmicParamName's own rule).
void deriveSaturationFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (const auto* spec = SaturationProcessor::findParamSpec (p.id))
            p.logarithmic = spec->logarithmic;
}

// Oversampling and OS Filter decide the latency the graph reads while
// addNode() prepares the node, so both land before it joins the graph
// (createLimiter's precedent): a loaded or duplicated FIR Saturation
// reports the right latency with no second rebuild.
std::unique_ptr<juce::AudioProcessor> createSaturation (const NodeDescriptor& d)
{
    auto saturation = std::make_unique<SaturationProcessor>();
    for (const auto& param : d.params)
        if (param.id == SaturationProcessor::oversamplingParamId || param.id == SaturationProcessor::osFilterParamId)
            saturation->setParamValue (param.id, param.defaultValue);
    // Reported from the start, not only once the graph prepares the node.
    saturation->syncLatencyToSettings();
    return saturation;
}

void restoreSaturation (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter&)
{
    if (auto* saturation = dynamic_cast<SaturationProcessor*> (&processor))
        saturation->setCustomCurve (d.curvePoints);
}

bool saturationParamAffectsLatency (uint32_t paramId)
{
    return paramId == SaturationProcessor::oversamplingParamId || paramId == SaturationProcessor::osFilterParamId;
}

bool syncSaturationLatency (juce::AudioProcessor& processor)
{
    auto* saturation = dynamic_cast<SaturationProcessor*> (&processor);
    return saturation != nullptr && saturation->syncLatencyToSettings();
}

void pollSaturation (const NodePollContext& ctx)
{
    auto* saturation = dynamic_cast<SaturationProcessor*> (ctx.graph.getLiveProcessor (ctx.id));
    if (saturation == nullptr)
        return;

    const auto readout = saturation->takeLiveReadout();
    const auto latency = saturation->getLatencySamples();
    const auto rate = saturation->getSampleRate();
    ctx.snapshot.saturationStates.push_back ({ ctx.id, readout.inputPeak, readout.outputPeak, readout.shaperPeak,
                                              readout.autoGainDb, latency,
                                              rate > 0.0 ? (float) (1000.0 * latency / rate) : 0.0f });

    SaturationCurveChange change { ctx.id, {} };
    saturation->computeTransferCurve (change.curve);
    ctx.snapshot.saturationCurves.push_back (change);
}

void saveSaturation (const NodeDescriptor& d, juce::ValueTree& vt)
{
    saveCurvePoints (vt, VT::CurvePoint, d.curvePoints);
}

// A node saved with fewer than two points (hand-edited file) keeps the
// default curve rather than an unevaluable one.
void loadSaturation (NodeDescriptor& d, const juce::ValueTree& vt)
{
    auto points = loadCurvePoints (vt, VT::CurvePoint);
    d.curvePoints = points.size() >= 2 ? std::move (points) : SaturationProcessor::defaultCustomCurve();
}

void writeSaturationBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("curvePoints", curvePointsToVar (d.curvePoints));
}
} // namespace

const NodeKindTraits& saturationTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Saturation,
        .wireName = "saturation",
        .buildDescriptor = &buildSaturation,
        .deriveParamFlags = &deriveSaturationFlags,
        .createProcessor = &createSaturation,
        .restoreLiveState = &restoreSaturation,
        .paramAffectsLatency = &saturationParamAffectsLatency,
        .syncLatency = &syncSaturationLatency,
        .pollState = &pollSaturation,
        .saveState = &saveSaturation,
        .loadState = &loadSaturation,
        .writeBridgeState = &writeSaturationBridge,
    };
    return traits;
}

} // namespace loom
