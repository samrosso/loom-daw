#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "OscillatorProcessor.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
using O = OscillatorProcessor;

// Env Out and Gate Out are unipolar Control outs. The other ports are MIDI
// or audio, which the range never reaches.
juce::Range<float> oscillatorPortRange (PortId port)
{
    return port == O::envOutPortId || port == O::gateOutPortId ? juce::Range<float> { 0.0f, 1.0f }
                                                               : juce::Range<float> { -1.0f, 1.0f };
}

// The overhaul's params and ports (OscillatorProcessor's overhaul DESIGN
// NOTE), appended and never renumbered. Every default is today's sound, so
// a project saved before them loads through here unchanged.
void addOverhaulParams (NodeDescriptor& d)
{
    addParamIfMissing (d, O::voiceModeParamId, "Voice Mode", 0.0f, { 0.0f, 2.0f }, true);
    addParamIfMissing (d, O::glideParamId, "Glide", 0.0f, { 0.0f, O::maxGlideMs });
    addParamIfMissing (d, O::glideModeParamId, "Glide Mode", 0.0f, { 0.0f, 1.0f }, true);
    addParamIfMissing (d, O::polyphonyParamId, "Voices", (float) O::defaultPolyphony, { 1.0f, (float) O::numVoices }, true);
    addParamIfMissing (d, O::velocityAmountParamId, "Velocity", 1.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::bendRangeParamId, "Bend Range", 2.0f, { 0.0f, O::maxBendRange }, true);
    addParamIfMissing (d, O::unisonSpreadParamId, "Spread", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::unisonBlendParamId, "Blend", 0.5f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::detuneCurveParamId, "Detune Curve", 0.0f, { 0.0f, 1.0f }, true);
    addParamIfMissing (d, O::driftParamId, "Drift", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::bWaveformParamId, "B Waveform", 3.0f, { 0.0f, 5.0f }, true);
    addParamIfMissing (d, O::bCoarseParamId, "B Coarse", 0.0f, { -24.0f, 24.0f });
    addParamIfMissing (d, O::bFineParamId, "B Fine", 0.0f, { -100.0f, 100.0f });
    addParamIfMissing (d, O::abMixParamId, "A/B Mix", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::ringParamId, "Ring", 0.0f, { 0.0f, 1.0f });
    addParamIfMissing (d, O::subLevelParamId, "Sub Level", O::subLevelRange.minDb, { O::subLevelRange.minDb, O::subLevelRange.maxDb });
    addParamIfMissing (d, O::subShapeParamId, "Sub Shape", 0.0f, { 0.0f, 1.0f }, true);
    addParamIfMissing (d, O::subOctaveParamId, "Sub Octave", 0.0f, { 0.0f, 1.0f }, true);

    for (const auto& [id, name] : { std::pair<PortId, const char*> { O::envOutPortId, "Env" },
                                    std::pair<PortId, const char*> { O::gateOutPortId, "Gate" } })
    {
        if (findNodePort (d, id, PortDirection::Out) != nullptr)
            continue;
        d.ports.push_back ({ id, name, PortKind::Control, PortDirection::Out, 0, false, 0.0f, 1.0f });
    }
}

void buildOscillator (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    // FM In is the one port with an approved "stereo wire sums L+R
    // into this mono input" decision behind it (the removed spec 2026-08-24-oscillator-fm-design (git history)); see
    // PortDescriptor::sumsWiderSources for why this is an explicit
    // per-port opt-in rather than inferred from `channels == 1`
    // alone. Asked of portSumsWiderSources() rather than written as
    // a literal `true` so this file and ProjectState::loadInto
    // (which rebuilds this descriptor on every load/undo/redo) can't
    // drift apart.
    d.ports.push_back ({ 3, "FM In", PortKind::Audio, PortDirection::In, 1,
                          portSumsWiderSources (d.kind, 3) });
    d.params.push_back ({ OscillatorProcessor::gainParamId, "Gain", -2.0f, { OscillatorProcessor::gainRange.minDb, OscillatorProcessor::gainRange.maxDb }, true });
    // Range 0..5 = Sine/Triangle/Square/Saw/Noise/Custom, in
    // OscillatorProcessor::Waveform's declaration order;
    // ui/src/nodes/DeviceNode.tsx's STEPPED_OPTION_LABELS["oscillator"]
    // ["Waveform"] list must match. "Custom" draws from
    // d.oscillatorWaveform (seeded below), edited via the same curve
    // editor CurveLfo uses.
    d.params.push_back ({ OscillatorProcessor::waveformParamId, "Waveform", 0.0f, { 0.0f, 5.0f }, true, std::nullopt, true });
    d.params.push_back ({ OscillatorProcessor::coarseTuneParamId, "Coarse Tune", 0.0f, { -24.0f, 24.0f }, true });
    d.params.push_back ({ OscillatorProcessor::fineTuneParamId, "Fine Tune", 0.0f, { -100.0f, 100.0f }, true });
    d.params.push_back ({ OscillatorProcessor::pulseWidthParamId, "Pulse Width", 0.5f, { 0.01f, 0.99f }, true });
    d.params.push_back ({ OscillatorProcessor::unisonVoicesParamId, "Unison Voices", 1.0f, { 1.0f, (float) OscillatorProcessor::maxUnisonVoices }, true, std::nullopt, true });
    d.params.push_back ({ OscillatorProcessor::unisonDetuneParamId, "Unison Detune", 0.0f, { 0.0f, 100.0f }, true });
    d.params.push_back ({ OscillatorProcessor::attackParamId, "Attack", 5.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ OscillatorProcessor::decayParamId, "Decay", 100.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ OscillatorProcessor::sustainParamId, "Sustain", 1.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ OscillatorProcessor::releaseParamId, "Release", 80.0f, { 0.0f, 2000.0f }, true });
    d.params.push_back ({ OscillatorProcessor::panParamId, "Pan", 0.0f, { -1.0f, 1.0f }, true });
    d.params.push_back ({ OscillatorProcessor::fmAmountParamId, "FM Amount", 0.0f, { 0.0f, 2.0f }, true });
    d.params.push_back ({ OscillatorProcessor::phaseParamId, "Phase", 0.0f, { 0.0f, 1.0f }, true });
    d.params.push_back ({ OscillatorProcessor::resetPhaseParamId, "Reset Phase", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Bypasses the Attack/Decay/Sustain/Release knobs and note-off
    // gating; the oscillator sounds for as long as the transport
    // runs. See OscillatorProcessor::alwaysOnEnabled.
    d.params.push_back ({ OscillatorProcessor::alwaysOnParamId, "Always On", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Seeded with OscillatorProcessor's constructor default so the
    // descriptor and the freshly-constructed live processor agree
    // from the start, same "descriptor default matches processor
    // default" contract as NodeKind::CurveLfo's curvePoints.
    d.oscillatorWaveform = OscillatorProcessor::defaultWaveformCurve();
    addOverhaulParams (d);
}

// Waveform::Custom's drawn shape, and one router-owned cell per Control out
// (Sequencer's shape). An empty curve (never built here) leaves the
// processor's own constructor default in place.
void restoreOscillator (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    auto* oscillator = dynamic_cast<OscillatorProcessor*> (&processor);
    if (oscillator == nullptr)
        return;

    oscillator->setWaveformCurve (d.oscillatorWaveform);
    const auto cellFor = [&] (PortId id) -> SourceValueBlock*
    {
        return findNodePort (d, id, PortDirection::Out) != nullptr ? router.getOrCreateSourceValueCell (d.id, id) : nullptr;
    };
    oscillator->setOutputCells (cellFor (O::envOutPortId), cellFor (O::gateOutPortId));
}

void saveOscillator (const NodeDescriptor& d, juce::ValueTree& vt)
{
    saveCurvePoints (vt, VT::OscWavePoint, d.oscillatorWaveform);
}

void loadOscillator (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.oscillatorWaveform = loadCurvePoints (vt, VT::OscWavePoint);
    addOverhaulParams (d);
}

// Same point shape as CurveLfo's curvePoints, its own key so the frontend
// never disambiguates by kind.
void writeOscillatorBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("oscillatorWaveform", curvePointsToVar (d.oscillatorWaveform));
}
} // namespace

const NodeKindTraits& oscillatorTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Oscillator,
        .wireName = "oscillator",
        .buildDescriptor = &buildOscillator,
        .createProcessor = &makeNodeProcessor<OscillatorProcessor>,
        .restoreLiveState = &restoreOscillator,
        .saveState = &saveOscillator,
        .loadState = &loadOscillator,
        .writeBridgeState = &writeOscillatorBridge,
        .portControlRange = &oscillatorPortRange,
        .sumsWiderSourcesPort = PortId { 3 },
    };
    return traits;
}

} // namespace loom
