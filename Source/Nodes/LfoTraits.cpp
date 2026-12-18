#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "LfoProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Mod Out reaches others only via ModulationRouter.
// Retrigger is a real MIDI input.
// syncDivisionParamId is named "Rate" on purpose.
// It shares LfoNode.tsx's Rate row with Hz.
void buildLfo (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.ports.push_back ({ 2, "Retrigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ LfoProcessor::rateHzParamId, "Rate", 1.0f, { minModRateHz, 20.0f }, true });
    d.params.push_back ({ LfoProcessor::waveformParamId, "Waveform", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    d.params.push_back ({ LfoProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ LfoProcessor::syncDivisionParamId, "Rate", 1.0f, { 0.25f, maxModLengthBeats }, true, std::nullopt, false });
    d.params.push_back ({ LfoProcessor::phaseOffsetParamId, "Phase", 0.0f, { 0.0f, 1.0f }, true });
    // Output stage. Defaults leave sound unchanged.
    d.params.push_back ({ LfoProcessor::amountParamId, "Amount", 1.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ LfoProcessor::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back (makeControlQualityParam());
}

// Output cell is router-owned, found by Control Out port.
void restoreLfo (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    if (auto* lfo = dynamic_cast<LfoProcessor*> (&processor))
    {
        if (const auto* port = findNodePort (d, LfoProcessor::modOutPortId, PortDirection::Out))
            lfo->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
        lfo->setRateBaseCell (router.getOrCreateBaseValueCell (d.id, LfoProcessor::syncDivisionParamId));
    }
}

void pollLfo (const NodePollContext& ctx)
{
    if (auto* lfo = dynamic_cast<LfoProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.lfoPhaseChanges.push_back ({ ctx.id, lfo->getCurrentPhase() });
}

void loadLfo (NodeDescriptor& d, const juce::ValueTree&)
{
    // Legacy division index becomes a beat length.
    reconcileBeatLengthParam (d, LfoProcessor::syncDivisionParamId, maxModLengthBeats);
    widenModRateParams (d, LfoProcessor::rateHzParamId, LfoProcessor::syncDivisionParamId);

    // Older saves behaved as Amount 1, Offset 0.
    addParamIfMissing (d, LfoProcessor::amountParamId, "Amount", 1.0f, { -1.0f, 1.0f });
    addParamIfMissing (d, LfoProcessor::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f });
}
} // namespace

const NodeKindTraits& lfoTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Lfo,
        .wireName = "lfo",
        .buildDescriptor = &buildLfo,
        .createProcessor = &makeNodeProcessor<LfoProcessor>,
        .restoreLiveState = &restoreLfo,
        .pollState = &pollLfo,
        .loadState = &loadLfo,
    };
    return traits;
}

} // namespace loom
