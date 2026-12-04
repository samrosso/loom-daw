#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "PianoRollProcessor.h"
#include "../Graph/GraphModel.h"
#include "../Graph/ModulationRouter.h"

namespace loom
{

namespace
{
// M10: a looping MIDI pattern source, see PianoRollProcessor.h. One
// "MIDI Out" port, wired the same way a plugin's "MIDI In" is
// (GraphModel::wireLiveConnection's real MIDI-edge branch). Starts
// with an empty pattern at the default length; the user fills it in
// via setPianoRollNotes (the frontend's step-grid editor,
// PianoRollNode.tsx).
void buildPianoRoll (NodeDescriptor& d)
{
    d.ports.push_back ({ PianoRollProcessor::midiOutPortId, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
    // Piano Roll v2 (D4 A): MIDI In passes through and records when armed.
    // ProjectState::addMissingPianoRollParts adds both to older projects.
    d.ports.push_back (PianoRollProcessor::makeMidiInPort());
    d.params.push_back (PianoRollProcessor::makeArmParam());
    d.patternLengthBeats = 8.0;   // 2 bars at 4/4
}

void restorePianoRoll (juce::AudioProcessor& processor, const NodeDescriptor& d, ModulationRouter& router)
{
    if (auto* pianoRoll = dynamic_cast<PianoRollProcessor*> (&processor))
    {
        pianoRoll->setPattern (d.midiNotes, d.patternLengthBeats);
        pianoRoll->setLanes (d.pianoRollLanes);
        // One router-owned cell per mod lane, keyed by its Control Out port.
        for (const auto& lane : d.pianoRollLanes)
            if (lane.kind == PianoRollLaneKind::Mod && findNodePort (d, portIdForPianoRollLane (lane.id), PortDirection::Out) != nullptr)
                pianoRoll->setLaneOutputCell (lane.id, router.getOrCreateSourceValueCell (d.id, portIdForPianoRollLane (lane.id)));
    }
}

void savePianoRoll (const NodeDescriptor& d, juce::ValueTree& vt)
{
    savePatternState (d, vt);
    for (const auto& lane : d.pianoRollLanes)
        vt.appendChild (pianoRollLaneToVT (lane), nullptr);
    vt.setProperty (VT::pianoRollWidth, static_cast<double> (d.pianoRollWidth), nullptr);
    vt.setProperty (VT::pianoRollHeight, static_cast<double> (d.pianoRollHeight), nullptr);
    vt.setProperty (VT::pianoRollScrollX, static_cast<double> (d.pianoRollScrollX), nullptr);
    vt.setProperty (VT::pianoRollScrollY, static_cast<double> (d.pianoRollScrollY), nullptr);
}

void loadPianoRoll (NodeDescriptor& d, const juce::ValueTree& vt)
{
    loadPatternState (d, vt, 1.0);
    assignMissingNoteIds (d.midiNotes);   // older files carry no ids
    d.pianoRollLanes = loadPianoRollLanes (vt);

    if (vt.hasProperty (VT::pianoRollWidth))
        d.pianoRollWidth = static_cast<float> (static_cast<double> (vt.getProperty (VT::pianoRollWidth)));
    if (vt.hasProperty (VT::pianoRollHeight))
        d.pianoRollHeight = static_cast<float> (static_cast<double> (vt.getProperty (VT::pianoRollHeight)));
    if (vt.hasProperty (VT::pianoRollScrollX))
        d.pianoRollScrollX = static_cast<float> (static_cast<double> (vt.getProperty (VT::pianoRollScrollX)));
    if (vt.hasProperty (VT::pianoRollScrollY))
        d.pianoRollScrollY = static_cast<float> (static_cast<double> (vt.getProperty (VT::pianoRollScrollY)));
}

void writePianoRollBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    writePatternBridgeState (d, obj);
    obj.setProperty ("pianoRollLanes", pianoRollLanesToVar (d.pianoRollLanes));
    obj.setProperty ("pianoRollWidth", static_cast<double> (d.pianoRollWidth));
    obj.setProperty ("pianoRollHeight", static_cast<double> (d.pianoRollHeight));
    obj.setProperty ("pianoRollScrollX", static_cast<double> (d.pianoRollScrollX));
    obj.setProperty ("pianoRollScrollY", static_cast<double> (d.pianoRollScrollY));
}
} // namespace

const NodeKindTraits& pianoRollTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::PianoRoll,
        .wireName = "pianoroll",
        .buildDescriptor = &buildPianoRoll,
        .createProcessor = &makeNodeProcessor<PianoRollProcessor>,
        .restoreLiveState = &restorePianoRoll,
        .saveState = &savePianoRoll,
        .loadState = &loadPianoRoll,
        .writeBridgeState = &writePianoRollBridge,
    };
    return traits;
}

} // namespace loom
