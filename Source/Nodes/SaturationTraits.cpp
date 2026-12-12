#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "SaturationProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// "Audio In" must be declared before "Sidechain In".
// Option labels live in DeviceNode.tsx, in enum order.
void buildSaturation (NodeDescriptor& d)
{
    d.ports.push_back ({ SaturationProcessor::audioInPortId, "Audio In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ SaturationProcessor::keyInPortId, "Sidechain In", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ SaturationProcessor::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });

    for (const auto& spec : SaturationProcessor::paramSpecs)
        d.params.push_back ({ spec.id, spec.name, spec.defaultValue, { spec.minValue, spec.maxValue },
                              true, std::nullopt, spec.stepped });

    d.curvePoints = SaturationProcessor::defaultCustomCurve();
}

// Force log taper for names the heuristic misses.
// dB params stay linear.
void deriveSaturationFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (const auto* spec = SaturationProcessor::findParamSpec (p.id))
            p.logarithmic = spec->logarithmic;
}

// Set before joining the graph, which reads latency.
std::unique_ptr<juce::AudioProcessor> createSaturation (const NodeDescriptor& d)
{
    auto saturation = std::make_unique<SaturationProcessor>();
    for (const auto& param : d.params)
        if (param.id == SaturationProcessor::oversamplingParamId || param.id == SaturationProcessor::osFilterParamId)
            saturation->setParamValue (param.id, param.defaultValue);
    // Reported from the start, before the graph prepares.
    saturation->syncLatencyToSettings (false);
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

bool syncSaturationLatency (juce::AudioProcessor& processor, bool reserve)
{
    auto* saturation = dynamic_cast<SaturationProcessor*> (&processor);
    return saturation != nullptr && saturation->syncLatencyToSettings (reserve);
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

// Under two points keeps the default curve.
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
