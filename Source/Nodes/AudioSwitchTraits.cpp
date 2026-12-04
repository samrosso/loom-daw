#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "AudioSwitchProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"
#include "../Graph/ModulationRouter.h"

#include <cmath>

namespace loom
{

namespace
{
// An audio source switcher: MidiSwitch's exact shape (see its case
// above), crossfading between audio signals instead of passing
// through one MIDI stream. See GraphTypes.h's NodeKind::AudioSwitch
// and AudioSwitchProcessor.h. Starts with 2 Audio-In ports plus one
// fixed Audio Out and one fixed Trigger In (MIDI); the user grows/
// shrinks the input count explicitly via the "+"/"✕" buttons
// (GraphModel::addAudioSwitchInput/removeAudioSwitchInput).
// Mode/Grid-division are ordinary stepped params, same precedent as
// MidiSwitch's; Rotation steps/Random weights/active-queued input are
// structured per-input data on audioSwitchRotation/audioSwitchWeights/
// audioSwitchActiveInput/audioSwitchQueuedInput, pushed via
// setAudioSwitchState/queueAudioSwitchInput below.
void buildAudioSwitch (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ 2, "Audio In 2", PortKind::Audio, PortDirection::In, 2 });
    d.ports.push_back ({ AudioSwitchProcessor::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    // Trigger mode's own external advance signal: a fixed,
    // non-removable port, same role as MidiSwitch's Trigger In.
    d.ports.push_back ({ AudioSwitchProcessor::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ AudioSwitchProcessor::modeParamId, "Mode", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    // Grid is a continuous beat length now; see MidiSwitch's
    // identical Grid param above for the rationale.
    d.params.push_back ({ AudioSwitchProcessor::gridDivisionParamId, "Grid", 4.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
    // Crossfade length in ms, 0 = hard cut. See makeFadeParam().
    d.params.push_back (AudioSwitchProcessor::makeFadeParam());
}

// The generic param restore already pushed Mode/Grid. The Rotation/Weights/
// queued-input schedule is structured state a knob can't represent.
void restoreAudioSwitch (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter&)
{
    auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (&processor);
    if (audioSwitch == nullptr)
        return;

    AudioSwitchMode mode = AudioSwitchMode::Manual;
    for (const auto& param : d.params)
        if (param.id == AudioSwitchProcessor::modeParamId)
            mode = static_cast<AudioSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (param.defaultValue))));

    const auto [gridNumerator, gridDenominator] = audioSwitchGridFractionFromParams (d.params);

    std::vector<PortId> inputPorts;
    for (const auto& port : d.ports)
        if (isSwitchableAudioSwitchInputPort (port))
            inputPorts.push_back (port.id);

    std::vector<AudioSwitchRotationStep> rotation (d.audioSwitchRotation.begin(), d.audioSwitchRotation.end());
    std::vector<AudioSwitchInputWeight> weights (d.audioSwitchWeights.begin(), d.audioSwitchWeights.end());

    audioSwitch->setSwitchState (mode, gridNumerator, gridDenominator, rotation, weights, inputPorts);

    if (d.audioSwitchQueuedInput.has_value())
        audioSwitch->queueInput (*d.audioSwitchQueuedInput);
}

void pollAudioSwitch (const NodePollContext& ctx)
{
    if (auto* audioSwitch = dynamic_cast<AudioSwitchProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.audioSwitchStateChanges.push_back ({ ctx.id, audioSwitch->getActiveInput(), audioSwitch->getPendingInput(),
                                                         audioSwitch->isSequenceLive() });
}

void saveAudioSwitch (const NodeDescriptor& d, juce::ValueTree& vt)
{
    saveSwitchSchedule (vt, VT::audioSwitchActiveInput, d.audioSwitchActiveInput,
                        VT::audioSwitchQueuedInput, d.audioSwitchQueuedInput,
                        VT::AudioSwitchRotationStepVT, d.audioSwitchRotation,
                        VT::AudioSwitchInputWeightVT, d.audioSwitchWeights);
}

void loadAudioSwitch (NodeDescriptor& d, const juce::ValueTree& vt)
{
    const bool legacyLengths = loadSwitchSchedule (vt, VT::audioSwitchActiveInput, d.audioSwitchActiveInput,
                        VT::audioSwitchQueuedInput, d.audioSwitchQueuedInput,
                        VT::AudioSwitchRotationStepVT, d.audioSwitchRotation,
                        VT::AudioSwitchInputWeightVT, d.audioSwitchWeights);

    // Same Grid migration as MidiSwitch, see reconcileBeatLengthParam.
    reconcileBeatLengthParam (d, AudioSwitchProcessor::gridDivisionParamId);

    // Steps saved as whole Grid units, before free lengths.
    if (legacyLengths)
        convertLegacySwitchStepLengths (d.audioSwitchRotation, d, AudioSwitchProcessor::gridDivisionParamId);
}

void writeAudioSwitchBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeSwitchBridgeState (obj, d.audioSwitchActiveInput, d.audioSwitchQueuedInput,
                            d.audioSwitchRotation, d.audioSwitchWeights);
}

// Mod Clips: AudioSwitch's shape with Control I/O, on the same processor in
// its Control signal mode (see AudioSwitchProcessor.h). Its traits live here
// because it has no processor of its own, and every hook below except
// build/create/restore is AudioSwitch's. Each "Mod In N" is a Control In
// port plus a hidden param mapped to it, Math's input scheme.
void buildModSwitch (NodeDescriptor& d)
{
    using A = AudioSwitchProcessor;
    for (PortId i = 1; i <= 2; ++i)
    {
        const auto name = "Mod In " + juce::String ((int) i);
        d.ports.push_back (A::makeControlInputPort (i, name));
        d.params.push_back (A::makeControlInputParam (i, name));
    }
    d.ports.push_back ({ A::audioOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
    d.ports.push_back ({ A::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ A::modeParamId, "Mode", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    d.params.push_back ({ A::gridDivisionParamId, "Grid", 4.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
    d.params.push_back (A::makeFadeParam ("Glide"));
}

std::unique_ptr<juce::AudioProcessor> createModSwitch (const NodeDescriptor&)
{
    return std::make_unique<AudioSwitchProcessor> (AudioSwitchProcessor::Signal::Control);
}

// AudioSwitch's restore plus the Control Out cell.
void restoreModSwitch (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    restoreAudioSwitch (processor, d, router);

    if (auto* modSwitch = dynamic_cast<AudioSwitchProcessor*> (&processor))
        if (const auto* port = findNodePort (d, AudioSwitchProcessor::audioOutPortId, PortDirection::Out))
            modSwitch->setOutputCell (router.getOrCreateSourceValueCell (d.id, port->id));
}
} // namespace

const NodeKindTraits& audioSwitchTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::AudioSwitch,
        .wireName = "audioSwitch",
        .buildDescriptor = &buildAudioSwitch,
        .createProcessor = &makeNodeProcessor<AudioSwitchProcessor>,
        .restoreLiveState = &restoreAudioSwitch,
        .pollState = &pollAudioSwitch,
        .saveState = &saveAudioSwitch,
        .loadState = &loadAudioSwitch,
        .writeBridgeState = &writeAudioSwitchBridge,
    };
    return traits;
}

const NodeKindTraits& modSwitchTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::ModSwitch,
        .wireName = "modSwitch",
        .buildDescriptor = &buildModSwitch,
        .createProcessor = &createModSwitch,
        .restoreLiveState = &restoreModSwitch,
        .pollState = &pollAudioSwitch,
        .saveState = &saveAudioSwitch,
        .loadState = &loadAudioSwitch,
        .writeBridgeState = &writeAudioSwitchBridge,
    };
    return traits;
}

} // namespace loom
