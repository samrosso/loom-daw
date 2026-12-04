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
// Modulation system: a free-running/tempo-synced control-rate
// source, see LfoProcessor.h. One Control output port whose value
// only reaches another node through a
// GraphModel::setControlTarget-created Control input port, wired via
// ModulationRouter, never through GraphModel::wireLiveConnection's
// audio/MIDI paths; plus one real MIDI input port ("Retrigger") that
// DOES go through the ordinary wireLiveConnection MIDI path (like a
// plugin's MIDI In): any Note On reaching it resets the LFO's phase
// to 0, see LfoProcessor.h's retrigger DESIGN NOTE.
// `syncDivisionParamId`'s displayed name is "Rate" (not "Length") on
// purpose: ui/src/nodes/LfoNode.tsx shows it in the same Rate row
// slot as rateHzParamId's "Rate", toggled by Sync, so the two must
// read as one control even though they're different params
// server-side. Unlike rateHzParamId's continuous Hz knob,
// syncDivisionParamId's raw value is a beat length rendered via a
// LengthField (bypassing ParamKnob), same
// "continuous Bars.Beat.16th picker" shape as MidiSwitch/AudioSwitch's
// Grid param below, range/stepped/default chosen to match: {0.25, 64}
// beats, stepped=false, default 1 beat (a quarter note).
void buildLfo (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.ports.push_back ({ 2, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ LfoProcessor::rateHzParamId, "Rate", 1.0f, { 0.01f, 20.0f }, true });
    d.params.push_back ({ LfoProcessor::waveformParamId, "Waveform", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    d.params.push_back ({ LfoProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ LfoProcessor::syncDivisionParamId, "Rate", 1.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
    d.params.push_back ({ LfoProcessor::phaseOffsetParamId, "Phase", 0.0f, { 0.0f, 1.0f }, true });
    // Output-stage attenuverter + DC bias applied to the waveform
    // before it leaves the Mod Out port; see LfoProcessor.h's
    // "output amount/offset" DESIGN NOTE. Amount default 1 / Offset
    // default 0 = unchanged behaviour.
    d.params.push_back ({ LfoProcessor::amountParamId, "Amount", 1.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ LfoProcessor::offsetParamId, "Offset", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back (makeControlQualityParam());
}

// Hands the processor a cell ModulationRouter owns (and never frees), see
// LfoProcessor.h's DESIGN NOTE. Looked up by the declared Control Out port.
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
    // The synced Rate was a stepped 10-option division index before it
    // became a direct beat length; see reconcileBeatLengthParam.
    reconcileBeatLengthParam (d, LfoProcessor::syncDivisionParamId);

    // Amount/Offset are output-stage knobs added after the LFO shipped. The
    // LFO sounded exactly like "Amount 1 / Offset 0" back then.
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
