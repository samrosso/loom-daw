#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "MidiSwitchProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// A MIDI source switcher, see GraphTypes.h's NodeKind::MidiSwitch
// and MidiSwitchProcessor.h. Starts with 2 Midi-In ports plus one
// Midi-Out; the user grows/shrinks the input count explicitly via
// the "+"/"✕" buttons on the node
// (GraphModel::addMidiSwitchInput/removeMidiSwitchInput) rather than
// it auto-growing on connect. Named "MIDI In N" to match the naming
// addMidiSwitchInput/removeMidiSwitchInput keep for every input
// added or renumbered after this point. Mode/Grid-division are
// ordinary stepped params (ride the generic setParam/ParamKnob
// machinery). Rotation steps, Random weights, and active/queued input
// are structured per-input data instead, carried on the descriptor's
// midiSwitchRotation/midiSwitchWeights/midiSwitchActiveInput/
// midiSwitchQueuedInput fields and pushed via the bespoke
// setMidiSwitchState/queueMidiSwitchInput calls below, mirroring how
// a Sequencer step's Velocity/Decay live on midiNotes rather than as
// node params.
void buildMidiSwitch (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    // Trigger mode's own external advance signal: a fixed,
    // non-removable port, deliberately not one of the growable
    // numbered inputs above (see MidiSwitchOutputProcessor::
    // triggerInPortId for why its id sits outside that range).
    d.ports.push_back ({ MidiSwitchOutputProcessor::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
    d.params.push_back ({ MidiSwitchOutputProcessor::modeParamId, "Mode", 0.0f, { 0.0f, 3.0f }, true, std::nullopt, true });
    // Grid is a continuous beat length now (a 3-segment Bars.Beat.16th
    // picker on the UI side, MidiSwitchNode.tsx), not a stepped index
    // into a fixed table. 4.0f default matches the old "1 bar"
    // choice; 0.25 floor matches the picker's sixteenth-note
    // granularity, 64.0 ceiling matches NOTE_DIVISIONS_BEATS' max
    // elsewhere in the app.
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

    // Grid was a stepped 4-option dropdown before the continuous
    // Bars.Beat.16th picker; see reconcileBeatLengthParam.
    reconcileBeatLengthParam (d, MidiSwitchOutputProcessor::gridDivisionParamId);

    // Steps saved as whole Grid units, before free lengths.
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
