#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MidiSwitchProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// Starts with two inputs, grown by "+" and "✕".
// Keep "MIDI In N" naming, matching add and remove.
// Mode and Grid are params; step data is not.
void buildMidiSwitch (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    // Fixed port, see triggerInPortId.
    d.ports.push_back ({ MidiSwitchOutputProcessor::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ MidiSwitchOutputProcessor::modeParamId, "Mode", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    // Grid in beats, sixteenth steps, default one bar.
    d.params.push_back ({ MidiSwitchOutputProcessor::gridDivisionParamId, "Grid", 4.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
}

void pollMidiSwitch (const NodePollContext& ctx)
{
    if (auto* midiSwitch = dynamic_cast<MidiSwitchOutputProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.midiSwitchStateChanges.push_back ({ ctx.id, midiSwitch->getActiveInput(), midiSwitch->getPendingInput(),
                                                         midiSwitch->isSequenceLive() });
}

void saveMidiSwitch (const NodeDescriptor& d, juce::ValueTree& vt)
{
    saveSwitchSchedule (vt, VT::midiSwitchActiveInput, d.midiSwitchActiveInput,
                        VT::midiSwitchQueuedInput, d.midiSwitchQueuedInput,
                        VT::MidiSwitchRotationStepVT, d.midiSwitchRotation,
                        VT::MidiSwitchInputWeightVT, d.midiSwitchWeights);
}

void loadMidiSwitch (NodeDescriptor& d, const juce::ValueTree& vt)
{
    const bool legacyLengths = loadSwitchSchedule (vt, VT::midiSwitchActiveInput, d.midiSwitchActiveInput,
                        VT::midiSwitchQueuedInput, d.midiSwitchQueuedInput,
                        VT::MidiSwitchRotationStepVT, d.midiSwitchRotation,
                        VT::MidiSwitchInputWeightVT, d.midiSwitchWeights);

    // Migrates the old stepped Grid.
    reconcileBeatLengthParam (d, MidiSwitchOutputProcessor::gridDivisionParamId);

    // Old saves counted steps in Grid units.
    if (legacyLengths)
        convertLegacySwitchStepLengths (d.midiSwitchRotation, d, MidiSwitchOutputProcessor::gridDivisionParamId);
}

void writeMidiSwitchBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writeSwitchBridgeState (obj, d.midiSwitchActiveInput, d.midiSwitchQueuedInput,
                            d.midiSwitchRotation, d.midiSwitchWeights);
}
} // namespace

const NodeKindTraits& midiSwitchTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::MidiSwitch,
        .wireName = "midiSwitch",
        .buildDescriptor = &buildMidiSwitch,
        .pollState = &pollMidiSwitch,
        .saveState = &saveMidiSwitch,
        .loadState = &loadMidiSwitch,
        .writeBridgeState = &writeMidiSwitchBridge,
    };
    return traits;
}

} // namespace loom
