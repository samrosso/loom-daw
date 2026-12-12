#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "OscillatorProcessor.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
using O = OscillatorProcessor;

// Only Env Out and Gate Out use the range.
juce::Range<float> oscillatorPortRange (PortId port)
{
    return port == O::envOutPortId || port == O::gateOutPortId ? juce::Range<float> { 0.0f, 1.0f }
                                                               : juce::Range<float> { -1.0f, 1.0f };
}

// Appended, never renumbered. Defaults keep old sound.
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
    addParamIfMissing (d, O::bSyncParamId, "B Sync", 0.0f, { 0.0f, 1.0f }, true);

    for (const auto& [id, name] : { std::pair<PortId, const char*> { O::envOutPortId, "Env Out" },
                                    std::pair<PortId, const char*> { O::gateOutPortId, "Gate Out" } })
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
    // Only FM In sums stereo to mono.
    // Ask portSumsWiderSources(), matching ProjectState::loadInto.
    d.ports.push_back ({ 3, "FM In", PortKind::Audio, PortDirection::In, 1,
                          portSumsWiderSources (d.kind, 3) });
    d.params.push_back ({ OscillatorProcessor::gainParamId, "Output Gain", -6.0f, { OscillatorProcessor::gainRange.minDb, OscillatorProcessor::gainRange.maxDb }, true });
    // Order matches Waveform and DeviceNode.tsx labels.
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
    // See OscillatorProcessor::alwaysOnEnabled.
    d.params.push_back ({ OscillatorProcessor::alwaysOnParamId, "Always On", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    // Matches the processor's own default.
    d.oscillatorWaveform = OscillatorProcessor::defaultWaveformCurve();
    addOverhaulParams (d);
}

// An empty curve keeps the processor default.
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

// Own key, so the frontend needn't check kind.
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
