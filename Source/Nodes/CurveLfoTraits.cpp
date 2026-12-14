#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "CurveLfoProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Same shape as Lfo, curvePoints replacing Waveform.
// Seeded to match the processor's default triangle.
void buildCurveLfo (NodeDescriptor& d)
{
    d.ports.push_back ({ CurveLfoProcessor::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.ports.push_back ({ 2, "Retrigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ CurveLfoProcessor::rateHzParamId, "Rate", 1.0f, { minModRateHz, 20.0f }, true });
    d.params.push_back ({ CurveLfoProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ CurveLfoProcessor::syncDivisionParamId, "Rate", 1.0f, { 0.25f, maxModLengthBeats }, true, std::nullopt, false });
    d.params.push_back ({ CurveLfoProcessor::phaseOffsetParamId, "Phase", 0.0f, { 0.0f, 1.0f }, true });
    for (auto& p : CurveLfoProcessor::makeAddedParams())
        d.params.push_back (p);
    d.params.push_back (makeControlQualityParam());
    d.curvePoints = { { 0.0f, 0.0f, 0.0f }, { 0.5f, 1.0f, 0.0f } };
}

// Slew sweeps logarithmically; the name heuristic misses it.
void deriveCurveLfoFlags (NodeDescriptor& d)
{
    for (auto& p : d.params)
        if (p.id == CurveLfoProcessor::slewMsParamId)
            p.logarithmic = true;
}

// Curve, then the output cell. Empty points keep the default.
void restoreCurveLfo (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    auto* curveLfo = dynamic_cast<CurveLfoProcessor*> (&processor);
    if (curveLfo == nullptr)
        return;

    curveLfo->setCurve (d.curvePoints);

    if (const auto* port = findNodePort (d, CurveLfoProcessor::modOutPortId, PortDirection::Out))
        curveLfo->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
    curveLfo->setRateBaseCell (router.getOrCreateBaseValueCell (d.id, CurveLfoProcessor::syncDivisionParamId));
}

void pollCurveLfo (const NodePollContext& ctx)
{
    if (auto* curveLfo = dynamic_cast<CurveLfoProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.curveLfoPhaseChanges.push_back ({ ctx.id, curveLfo->getCurrentPhase() });
}

void saveCurveLfo (const NodeDescriptor& d, juce::ValueTree& vt)
{
    saveCurvePoints (vt, VT::CurvePoint, d.curvePoints);
}

void loadCurveLfo (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.curvePoints = loadCurvePoints (vt, VT::CurvePoint);

    using C = CurveLfoProcessor;
    widenModRateParams (d, C::rateHzParamId, C::syncDivisionParamId);
    widenParamRange (d, C::delayBeatsParamId, { 0.0f, C::maxTimeBeats });
    widenParamRange (d, C::riseBeatsParamId, { 0.0f, C::maxTimeBeats });
}

void writeCurveLfoBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("curvePoints", curvePointsToVar (d.curvePoints));
}
} // namespace

const NodeKindTraits& curveLfoTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::CurveLfo,
        .wireName = "curveLfo",
        .buildDescriptor = &buildCurveLfo,
        .deriveParamFlags = &deriveCurveLfoFlags,
        .createProcessor = &makeNodeProcessor<CurveLfoProcessor>,
        .restoreLiveState = &restoreCurveLfo,
        .pollState = &pollCurveLfo,
        .saveState = &saveCurveLfo,
        .loadState = &loadCurveLfo,
        .writeBridgeState = &writeCurveLfoBridge,
    };
    return traits;
}

} // namespace loom
