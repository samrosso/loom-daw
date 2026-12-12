#include "NodeEditBridge.h"
#include "BridgeArgs.h"
#include "../../Arrangement/ArrangementJson.h"
#include "../../Nodes/NodeTraitsSupport.h"

namespace loom
{

using namespace bridge;

namespace
{
juce::var patchWithNewPort (const ProjectController& controller, NodeId nodeId,
                            const graphwire::TopologySnapshot& before, const std::vector<PortId>& portsBefore)
{
    auto patch = graphwire::nodePatchToVar (controller, nodeId, before);
    graphwire::addNewPortId (patch, controller, nodeId, portsBefore);
    return patch;
}
} // namespace

void NodeEditBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("setTunnelChannel", this, &NodeEditBridge::handleSetTunnelChannel);
    r.add ("renameTunnelChannel", this, &NodeEditBridge::handleRenameTunnelChannel);
    r.add ("setTunnelKind", this, &NodeEditBridge::handleSetTunnelKind);
    r.add ("setNoteText", this, &NodeEditBridge::handleSetNoteText);
    r.add ("setNoteStyle", this, &NodeEditBridge::handleSetNoteStyle);
    r.add ("setNoteSize", this, &NodeEditBridge::handleSetNoteSize);
    r.add ("setMeterSize", this, &NodeEditBridge::handleSetMeterSize);
    r.add ("resetMeterLoudness", this, &NodeEditBridge::handleResetMeterLoudness);
    r.add ("setPianoRollSize", this, &NodeEditBridge::handleSetPianoRollSize);
    r.add ("setPianoRollScroll", this, &NodeEditBridge::handleSetPianoRollScroll);
    r.add ("setEditorView", this, &NodeEditBridge::handleSetEditorView);
    r.add ("addMixerInput", this, &NodeEditBridge::handleAddMixerInput);
    r.add ("removeMixerInput", this, &NodeEditBridge::handleRemoveMixerInput);
    r.add ("renameMixerInput", this, &NodeEditBridge::handleRenameMixerInput);
    r.add ("addAudioLoopTrack", this, &NodeEditBridge::handleAddAudioLoopTrack);
    r.add ("removeAudioLoopTrack", this, &NodeEditBridge::handleRemoveAudioLoopTrack);
    r.add ("setAudioLoopTracks", this, &NodeEditBridge::handleSetAudioLoopTracks);
    r.add ("addMathInput", this, &NodeEditBridge::handleAddMathInput);
    r.add ("removeMathInput", this, &NodeEditBridge::handleRemoveMathInput);
    r.add ("addMidiSplitterOutput", this, &NodeEditBridge::handleAddMidiSplitterOutput);
    r.add ("removeMidiSplitterOutput", this, &NodeEditBridge::handleRemoveMidiSplitterOutput);
    r.add ("addMacroKnob", this, &NodeEditBridge::handleAddMacroKnob);
    r.add ("removeMacroKnob", this, &NodeEditBridge::handleRemoveMacroKnob);
    r.add ("renameMacroKnob", this, &NodeEditBridge::handleRenameMacroKnob);
    r.add ("renameMacroNode", this, &NodeEditBridge::handleRenameMacroNode);
    r.add ("addButtonMacroButton", this, &NodeEditBridge::handleAddButtonMacroButton);
    r.add ("removeButtonMacroButton", this, &NodeEditBridge::handleRemoveButtonMacroButton);
    r.add ("renameButtonMacroButton", this, &NodeEditBridge::handleRenameButtonMacroButton);
    r.add ("pressButtonMacroButton", this, &NodeEditBridge::handlePressButtonMacroButton);
    r.add ("setPianoRollNotes", this, &NodeEditBridge::handleSetPianoRollNotes);
    r.add ("previewPianoRollNote", this, &NodeEditBridge::handlePreviewPianoRollNote);
    r.add ("setPianoRollLanes", this, &NodeEditBridge::handleSetPianoRollLanes);
    r.add ("releasePianoRollPreviews", this, &NodeEditBridge::handleReleasePianoRollPreviews);
    r.add ("takePianoRollInputNotes", this, &NodeEditBridge::handleTakePianoRollInputNotes);
    r.add ("importPianoRollMidi", this, &NodeEditBridge::handleImportPianoRollMidi);
    r.add ("exportPianoRollMidi", this, &NodeEditBridge::handleExportPianoRollMidi);
    r.add ("setSequencerSteps", this, &NodeEditBridge::handleSetSequencerSteps);
    r.add ("setSequencerRate", this, &NodeEditBridge::handleSetSequencerRate);
    r.add ("setDrumPatternSteps", this, &NodeEditBridge::handleSetDrumPatternSteps);
    r.add ("setDrumPatternRate", this, &NodeEditBridge::handleSetDrumPatternRate);
    r.add ("loadDrumPadSample", this, &NodeEditBridge::handleLoadDrumPadSample);
    r.add ("loadDrumPadSamples", this, &NodeEditBridge::handleLoadDrumPadSamples);
    r.add ("clearDrumPad", this, &NodeEditBridge::handleClearDrumPad);
    r.add ("renameDrumPad", this, &NodeEditBridge::handleRenameDrumPad);
    r.add ("setDrumPadReverse", this, &NodeEditBridge::handleSetDrumPadReverse);
    r.add ("setDrumPadOutput", this, &NodeEditBridge::handleSetDrumPadOutput);
    r.add ("auditionDrumPad", this, &NodeEditBridge::handleAuditionDrumPad);
    r.add ("setDrumSynthType", this, &NodeEditBridge::handleSetDrumSynthType);
    r.add ("auditionDrumSynth", this, &NodeEditBridge::handleAuditionDrumSynth);
    r.add ("armChordLearn", this, &NodeEditBridge::handleArmChordLearn);
    r.add ("renderDrumSynthPreview", this, &NodeEditBridge::handleRenderDrumSynthPreview);
    r.add ("setMidiSwitchState", this, &NodeEditBridge::handleSetMidiSwitchState);
    r.add ("setCurveLfoPoints", this, &NodeEditBridge::handleSetCurveLfoPoints);
    r.add ("setOscillatorWaveform", this, &NodeEditBridge::handleSetOscillatorWaveform);
    r.add ("setSaturationCurve", this, &NodeEditBridge::handleSetSaturationCurve);
    r.add ("getSaturationModeACurve", this, &NodeEditBridge::handleGetSaturationModeACurve);
    r.add ("queueMidiSwitchInput", this, &NodeEditBridge::handleQueueMidiSwitchInput);
    r.add ("addMidiSwitchInput", this, &NodeEditBridge::handleAddMidiSwitchInput);
    r.add ("removeMidiSwitchInput", this, &NodeEditBridge::handleRemoveMidiSwitchInput);
    r.add ("setAudioSwitchState", this, &NodeEditBridge::handleSetAudioSwitchState);
    r.add ("queueAudioSwitchInput", this, &NodeEditBridge::handleQueueAudioSwitchInput);
    r.add ("addAudioSwitchInput", this, &NodeEditBridge::handleAddAudioSwitchInput);
    r.add ("removeAudioSwitchInput", this, &NodeEditBridge::handleRemoveAudioSwitchInput);
    r.add ("renameSwitchInput", this, &NodeEditBridge::handleRenameSwitchInput);
}

juce::var NodeEditBridge::handleSetTunnelChannel (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setTunnelChannel (nodeId, args[1].toString()));
}

juce::var NodeEditBridge::handleRenameTunnelChannel (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.renameTunnelChannel (nodeId, args[1].toString()));
}

juce::var NodeEditBridge::handleSetTunnelKind (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto kind = portKindFromString (args[1].toString());
    if (! kind.has_value())
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setTunnelKind (nodeId, *kind));
}

juce::var NodeEditBridge::handleSetNoteText (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setNoteText (nodeId, args[1].toString()));
}

juce::var NodeEditBridge::handleSetNoteStyle (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto fontSize = static_cast<int> (args[1]);
    return juce::var (controller.setNoteStyle (nodeId, fontSize, args[2].toString()));
}

juce::var NodeEditBridge::handleSetNoteSize (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto width = static_cast<float> (static_cast<double> (args[1]));
    const auto height = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.setNoteSize (nodeId, width, height));
}

juce::var NodeEditBridge::handleSetMeterSize (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto width = static_cast<float> (static_cast<double> (args[1]));
    const auto height = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.setMeterSize (nodeId, width, height));
}

juce::var NodeEditBridge::handleResetMeterLoudness (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);
    return juce::var (controller.resetMeterLoudness (static_cast<NodeId> (static_cast<int64_t> (args[0]))));
}

juce::var NodeEditBridge::handleSetPianoRollSize (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto width = static_cast<float> (static_cast<double> (args[1]));
    const auto height = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.setPianoRollSize (nodeId, width, height));
}

juce::var NodeEditBridge::handleSetPianoRollScroll (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto x = static_cast<float> (static_cast<double> (args[1]));
    const auto y = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.setPianoRollScroll (nodeId, x, y));
}

juce::var NodeEditBridge::handleSetEditorView (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setEditorView (nodeId, args[1].toString()));
}

juce::var NodeEditBridge::handleAddMixerInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addMixerInput (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveMixerInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    // Patch `edges` carry survivors re-pointed at new port ids.
    const auto before = snapshotGraphTopology();
    if (! controller.removeMixerInput (nodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleRenameMixerInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    return juce::var (controller.renameMixerInput (nodeId, portId, args[2].toString()));
}

juce::var NodeEditBridge::handleAddAudioLoopTrack (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addAudioLoopTrack (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveAudioLoopTrack (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    // Patch also carries re-pointed survivors.
    const auto before = snapshotGraphTopology();
    if (! controller.removeAudioLoopTrack (nodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleSetAudioLoopTracks (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto loopLengthBeats = static_cast<double> (args[2]);
    return juce::var (controller.setAudioLoopTracks (nodeId, audioLoopTracksFromVar (args[1]), loopLengthBeats));
}

juce::var NodeEditBridge::handleAddMacroKnob (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addMacroKnob (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleAddMathInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addMathInput (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveMathInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // The dropped wire shows in removedEdgeIds.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.removeMathInput (nodeId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleAddMidiSplitterOutput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addMidiSplitterOutput (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveMidiSplitterOutput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    // Survivors ride in `edges`, removed cables in removedEdgeIds.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    const auto before = snapshotGraphTopology();
    if (! controller.removeMidiSplitterOutput (nodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleRemoveMacroKnob (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    // Patch `edges` carry later knobs' wires, re-pointed.
    const auto before = snapshotGraphTopology();
    if (! controller.removeMacroKnob (nodeId, static_cast<int> (args[1])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleRenameMacroKnob (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.renameMacroKnob (nodeId, static_cast<int> (args[1]), args[2].toString()));
}

juce::var NodeEditBridge::handleRenameMacroNode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.renameMacroNode (nodeId, args[1].toString()));
}

juce::var NodeEditBridge::handleAddButtonMacroButton (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addButtonMacroButton (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveButtonMacroButton (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto buttonId = static_cast<uint32_t> (static_cast<int> (args[1]));
    // Surviving button ids never move. Only wires drop.
    const auto before = snapshotGraphTopology();
    if (! controller.removeButtonMacroButton (nodeId, buttonId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleRenameButtonMacroButton (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto buttonId = static_cast<uint32_t> (static_cast<int> (args[1]));
    return juce::var (controller.renameButtonMacroButton (nodeId, buttonId, args[2].toString()));
}

juce::var NodeEditBridge::handlePressButtonMacroButton (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto buttonId = static_cast<uint32_t> (static_cast<int> (args[1]));
    const auto down = static_cast<bool> (args[2]);
    controller.pressButtonMacroButton (nodeId, buttonId, down);
    return juce::var (true);
}

juce::var NodeEditBridge::handleSetPianoRollNotes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto lengthBeats = static_cast<double> (args[2]);

    std::vector<MidiNoteDescriptor> notes;
    if (const auto* notesArray = args[1].getArray())
    {
        for (const auto& noteVar : *notesArray)
        {
            MidiNoteDescriptor note;
            note.pitch = static_cast<int> (noteVar.getProperty ("pitch", 60));
            note.startBeat = static_cast<double> (noteVar.getProperty ("startBeat", 0.0));
            note.lengthBeats = static_cast<double> (noteVar.getProperty ("lengthBeats", 0.25));
            note.velocity = static_cast<float> (static_cast<double> (noteVar.getProperty ("velocity", 1.0)));
            note.chance = juce::jlimit (0.0f, 1.0f, static_cast<float> (static_cast<double> (noteVar.getProperty ("chance", 1.0))));
            note.id = static_cast<int> (noteVar.getProperty ("id", 0));
            notes.push_back (note);
        }
    }

    controller.setPianoRollNotes (nodeId, notes, lengthBeats);
    return juce::var (true);
}

// [nodeId, lanes]. Returns the node's patch: a mod lane changes its ports.
juce::var NodeEditBridge::handleSetPianoRollLanes (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.setPianoRollLanes (nodeId, pianoRollLanesFromVar (args[1])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

// [nodeId, pitch, velocity 0..1, on]
juce::var NodeEditBridge::handlePreviewPianoRollNote (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (false);
    controller.previewPianoRollNote (static_cast<NodeId> (static_cast<int64_t> (args[0])),
                                     static_cast<int> (args[1]),
                                     static_cast<float> (static_cast<double> (args[2])),
                                     static_cast<bool> (args[3]));
    return juce::var (true);
}

juce::var NodeEditBridge::handleReleasePianoRollPreviews (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);
    controller.releasePianoRollPreviews (static_cast<NodeId> (static_cast<int64_t> (args[0])));
    return juce::var (true);
}

// Returns { notes: [{ pitch, velocity }], held }.
juce::var NodeEditBridge::handleTakePianoRollInputNotes (const juce::Array<juce::var>& args)
{
    auto* result = new juce::DynamicObject();
    juce::Array<juce::var> notes;
    int held = 0;
    if (hasArgs (args, 1))
    {
        const auto input = controller.takePianoRollInputNotes (static_cast<NodeId> (static_cast<int64_t> (args[0])));
        for (const auto& [pitch, velocity] : input.notes)
        {
            auto* n = new juce::DynamicObject();
            n->setProperty ("pitch", pitch);
            n->setProperty ("velocity", static_cast<double> (velocity));
            notes.add (juce::var (n));
        }
        held = input.held;
    }
    result->setProperty ("notes", notes);
    result->setProperty ("held", held);
    return juce::var (result);
}

// Async: owns a real file dialog.
void NodeEditBridge::handleImportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 1))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    // Optional path from a dropped file skips the dialog.
    if (args.size() >= 2 && args[1].isString() && args[1].toString().isNotEmpty())
    {
        const juce::File file (args[1].toString());
        const auto before = snapshotGraphTopology();
        if (! file.existsAsFile() || ! controller.importPianoRollMidi (nodeId, file))
        {
            complete (juce::var (false));
            return;
        }
        complete (graphwire::nodePatchToVar (controller, nodeId, before));
        return;
    }

    midiImportChooser = std::make_unique<juce::FileChooser> ("Import MIDI...", juce::File{}, "*.mid;*.midi");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;

    midiImportChooser->launchAsync (chooserFlags, [this, nodeId, complete] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();

        if (! file.existsAsFile())
        {
            complete (juce::var (false));
            return;
        }

        // Returns a node patch.
        const auto before = snapshotGraphTopology();
        if (! controller.importPianoRollMidi (nodeId, file))
        {
            complete (juce::var (false));
            return;
        }
        complete (graphwire::nodePatchToVar (controller, nodeId, before));
    });
}

void NodeEditBridge::handleExportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 1))
    {
        complete (juce::var (false));
        return;
    }

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId);
    const juce::String suggestedName = juce::File::createLegalFileName (
        desc != nullptr && desc->name.isNotEmpty() ? desc->name : juce::String ("Piano Roll")) + ".mid";

    midiExportChooser = std::make_unique<juce::FileChooser> ("Export MIDI...",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile (suggestedName), "*.mid");

    const auto chooserFlags = juce::FileBrowserComponent::saveMode
                             | juce::FileBrowserComponent::warnAboutOverwriting;

    midiExportChooser->launchAsync (chooserFlags, [this, nodeId, complete] (const juce::FileChooser& fc)
    {
        auto file = fc.getResult();

        if (file == juce::File{})
        {
            complete (juce::var (false));
            return;
        }

        if (! file.hasFileExtension ("mid"))
            file = file.withFileExtension ("mid");

        complete (juce::var (controller.exportPianoRollMidi (nodeId, file)));
    });
}

juce::var NodeEditBridge::handleSetSequencerSteps (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto lengthBeats = static_cast<double> (args[2]);

    std::vector<MidiNoteDescriptor> notes;
    if (const auto* notesArray = args[1].getArray())
    {
        for (const auto& noteVar : *notesArray)
        {
            MidiNoteDescriptor note;
            // Clamped by setSequencerSteps. Absent means fixedPitch.
            note.pitch = static_cast<int> (noteVar.getProperty ("pitch", 60));   // 60 = SequencerProcessor::fixedPitch
            note.startBeat = static_cast<double> (noteVar.getProperty ("startBeat", 0.0));
            note.lengthBeats = static_cast<double> (noteVar.getProperty ("lengthBeats", 0.25));
            note.velocity = static_cast<float> (static_cast<double> (noteVar.getProperty ("velocity", 0.0)));
            note.chance = static_cast<float> (static_cast<double> (noteVar.getProperty ("chance", 1.0)));
            note.ratchet = static_cast<int> (noteVar.getProperty ("ratchet", 1));
            note.condition = static_cast<int> (noteVar.getProperty ("condition", 0));
            note.link = static_cast<int> (noteVar.getProperty ("link", 0));
            notes.push_back (note);
        }
    }

    auto* result = new juce::DynamicObject();
    result->setProperty ("ok", true);
    result->setProperty ("clampedPitches", controller.setSequencerSteps (nodeId, notes, lengthBeats));
    return juce::var (result);
}

juce::var NodeEditBridge::handleSetSequencerRate (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto rateIndex = static_cast<int> (args[1]);

    controller.setSequencerRate (nodeId, rateIndex);
    return juce::var (true);
}

juce::var NodeEditBridge::handleSetDrumPatternSteps (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto lengthBeats = static_cast<double> (args[2]);

    std::vector<MidiNoteDescriptor> notes;
    if (const auto* notesArray = args[1].getArray())
    {
        for (const auto& noteVar : *notesArray)
        {
            MidiNoteDescriptor note;
            note.pitch = static_cast<int> (noteVar.getProperty ("pitch", 0));
            note.startBeat = static_cast<double> (noteVar.getProperty ("startBeat", 0.0));
            note.lengthBeats = static_cast<double> (noteVar.getProperty ("lengthBeats", 0.25));
            note.velocity = static_cast<float> (static_cast<double> (noteVar.getProperty ("velocity", 1.0)));
            notes.push_back (note);
        }
    }

    return juce::var (controller.setDrumPatternSteps (nodeId, std::move (notes), lengthBeats));
}

juce::var NodeEditBridge::handleSetDrumPatternRate (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.setDrumPatternRate (nodeId, static_cast<int> (args[1])));
}

juce::var NodeEditBridge::handleLoadDrumPadSample (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.loadDrumPadSample (nodeId, static_cast<int> (args[1]), juce::File (args[2].toString())))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleLoadDrumPadSamples (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    juce::Array<juce::File> files;
    if (const auto* paths = args[2].getArray())
        for (const auto& p : *paths)
            files.add (juce::File (p.toString()));

    const auto before = snapshotGraphTopology();
    const auto result = controller.loadDrumPadSamples (nodeId, static_cast<int> (args[1]), files);
    if (! result.ok)
        return juce::var (false);

    auto patch = graphwire::nodePatchToVar (controller, nodeId, before);
    if (auto* obj = patch.getDynamicObject())
        obj->setProperty ("skipped", result.skipped);
    return patch;
}

juce::var NodeEditBridge::handleClearDrumPad (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.clearDrumPad (nodeId, static_cast<int> (args[1])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleRenameDrumPad (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.renameDrumPad (nodeId, static_cast<int> (args[1]), args[2].toString()))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleSetDrumPadReverse (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.setDrumPadReverse (nodeId, static_cast<int> (args[1]), static_cast<bool> (args[2])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleSetDrumPadOutput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.setDrumPadOutput (nodeId, static_cast<int> (args[1]), static_cast<bool> (args[2])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleAuditionDrumPad (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 4))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto velocity = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.auditionDrumPad (nodeId, static_cast<int> (args[1]), velocity, static_cast<bool> (args[3])));
}

juce::var NodeEditBridge::handleSetDrumSynthType (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    if (! controller.setDrumSynthType (nodeId, static_cast<int> (args[1])))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleAuditionDrumSynth (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto velocity = static_cast<float> (static_cast<double> (args[2]));
    return juce::var (controller.auditionDrumSynth (nodeId, static_cast<int> (args[1]), velocity));
}

juce::var NodeEditBridge::handleArmChordLearn (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    return juce::var (controller.armChordLearn (nodeId, static_cast<int> (args[1])));
}

juce::var NodeEditBridge::handleRenderDrumSynthPreview (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    constexpr double previewSampleRate = 44100.0;
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const int columns = juce::jlimit (8, 2048, static_cast<int> (args[1]));
    const auto samples = controller.renderDrumSynthPreview (nodeId, previewSampleRate);
    if (samples.empty())
        return juce::var (false);

    juce::Array<juce::var> peaks;
    peaks.ensureStorageAllocated (columns * 3);
    const double perColumn = (double) samples.size() / columns;
    for (int c = 0; c < columns; ++c)
    {
        const auto from = (size_t) (c * perColumn);
        const auto to = juce::jmax (from + 1, juce::jmin (samples.size(), (size_t) ((c + 1) * perColumn)));
        float lo = 0.0f, hi = 0.0f;
        double squares = 0.0;
        for (auto i = from; i < to && i < samples.size(); ++i)
        {
            lo = juce::jmin (lo, samples[i]);
            hi = juce::jmax (hi, samples[i]);
            squares += (double) samples[i] * samples[i];
        }
        peaks.add (lo);
        peaks.add (hi);
        peaks.add (std::sqrt (squares / (double) (to - from)));
    }

    auto* result = new juce::DynamicObject();
    result->setProperty ("durationMs", (double) samples.size() * 1000.0 / previewSampleRate);
    result->setProperty ("peaks", peaks);
    return juce::var (result);
}

juce::var NodeEditBridge::handleSetMidiSwitchState (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 6))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto mode = static_cast<MidiSwitchMode> (juce::jlimit (0, 3, static_cast<int> (args[1])));
    const auto gridNumerator = static_cast<int> (args[2]);
    const auto gridDenominator = static_cast<int> (args[3]);

    std::vector<MidiSwitchRotationStep> rotation;
    if (const auto* rotationArray = args[4].getArray())
    {
        for (const auto& stepVar : *rotationArray)
        {
            MidiSwitchRotationStep step;
            step.inputPort = static_cast<PortId> (static_cast<int> (stepVar.getProperty ("inputPort", 0)));
            step.lengthBeats = snapSequenceStepBeats (static_cast<double> (stepVar.getProperty ("lengthBeats", 4.0)));
            rotation.push_back (step);
        }
    }

    std::vector<MidiSwitchInputWeight> weights;
    if (const auto* weightsArray = args[5].getArray())
    {
        for (const auto& weightVar : *weightsArray)
        {
            MidiSwitchInputWeight weight;
            weight.inputPort = static_cast<PortId> (static_cast<int> (weightVar.getProperty ("inputPort", 0)));
            weight.weight = static_cast<float> (static_cast<double> (weightVar.getProperty ("weight", 1.0)));
            weights.push_back (weight);
        }
    }

    controller.setMidiSwitchState (nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    return juce::var (true);
}

juce::var NodeEditBridge::handleSetCurveLfoPoints (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    controller.setCurveLfoPoints (nodeId, curvePointsFromVar (args[1]));
    return juce::var (true);
}

juce::var NodeEditBridge::handleSetOscillatorWaveform (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    std::vector<CurveLfoPoint> points;
    if (const auto* pointsArray = args[1].getArray())
    {
        for (const auto& pointVar : *pointsArray)
        {
            CurveLfoPoint point;
            point.x = static_cast<float> (static_cast<double> (pointVar.getProperty ("x", 0.0)));
            point.y = static_cast<float> (static_cast<double> (pointVar.getProperty ("y", 0.0)));
            point.curve = static_cast<float> (static_cast<double> (pointVar.getProperty ("curve", 0.0)));
            points.push_back (point);
        }
    }

    controller.setOscillatorWaveform (nodeId, points);
    return juce::var (true);
}

// Returns false for a refused curve.
juce::var NodeEditBridge::handleSetSaturationCurve (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));

    std::vector<CurveLfoPoint> points;
    if (const auto* pointsArray = args[1].getArray())
    {
        for (const auto& pointVar : *pointsArray)
        {
            CurveLfoPoint point;
            point.x = static_cast<float> (static_cast<double> (pointVar.getProperty ("x", 0.0)));
            point.y = static_cast<float> (static_cast<double> (pointVar.getProperty ("y", 0.0)));
            point.curve = static_cast<float> (static_cast<double> (pointVar.getProperty ("curve", 0.0)));
            points.push_back (point);
        }
    }

    return juce::var (controller.setSaturationCurve (nodeId, points));
}

// `(nodeId, count)` -> number[]: Mode A's shape over shaper input -1..+1.
juce::var NodeEditBridge::handleGetSaturationModeACurve (const juce::Array<juce::var>& args)
{
    juce::Array<juce::var> out;
    if (! hasArgs (args, 2))
        return out;

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    for (const float y : controller.getSaturationModeACurve (nodeId, static_cast<int> (args[1])))
        out.add (static_cast<double> (y));
    return out;
}

juce::var NodeEditBridge::handleQueueMidiSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto inputPort = static_cast<PortId> (static_cast<int> (args[1]));

    controller.queueMidiSwitchInput (nodeId, inputPort);
    return juce::var (true);
}

juce::var NodeEditBridge::handleAddMidiSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch, avoiding a full refetch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addMidiSwitchInput (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveMidiSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    const auto before = snapshotGraphTopology();
    if (! controller.removeMidiSwitchInput (nodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

juce::var NodeEditBridge::handleSetAudioSwitchState (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 6))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto mode = static_cast<AudioSwitchMode> (juce::jlimit (0, 3, static_cast<int> (args[1])));
    const auto gridNumerator = static_cast<int> (args[2]);
    const auto gridDenominator = static_cast<int> (args[3]);

    std::vector<AudioSwitchRotationStep> rotation;
    if (const auto* rotationArray = args[4].getArray())
    {
        for (const auto& stepVar : *rotationArray)
        {
            AudioSwitchRotationStep step;
            step.inputPort = static_cast<PortId> (static_cast<int> (stepVar.getProperty ("inputPort", 0)));
            step.lengthBeats = snapSequenceStepBeats (static_cast<double> (stepVar.getProperty ("lengthBeats", 4.0)));
            rotation.push_back (step);
        }
    }

    std::vector<AudioSwitchInputWeight> weights;
    if (const auto* weightsArray = args[5].getArray())
    {
        for (const auto& weightVar : *weightsArray)
        {
            AudioSwitchInputWeight weight;
            weight.inputPort = static_cast<PortId> (static_cast<int> (weightVar.getProperty ("inputPort", 0)));
            weight.weight = static_cast<float> (static_cast<double> (weightVar.getProperty ("weight", 1.0)));
            weights.push_back (weight);
        }
    }

    controller.setAudioSwitchState (nodeId, mode, gridNumerator, gridDenominator, rotation, weights);
    return juce::var (true);
}

juce::var NodeEditBridge::handleQueueAudioSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto inputPort = static_cast<PortId> (static_cast<int> (args[1]));

    controller.queueAudioSwitchInput (nodeId, inputPort);
    return juce::var (true);
}

juce::var NodeEditBridge::handleAddAudioSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    // Returns a node patch.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto before = snapshotGraphTopology();
    const auto portsBefore = graphwire::portIdsOf (controller, nodeId);
    if (! controller.addAudioSwitchInput (nodeId))
        return juce::var (false);
    return patchWithNewPort (controller, nodeId, before, portsBefore);
}

juce::var NodeEditBridge::handleRemoveAudioSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    const auto before = snapshotGraphTopology();
    if (! controller.removeAudioSwitchInput (nodeId, portId))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

// MIDI/Audio Clips: renameSwitchInput(nodeId, portId, name). See
// ProjectController::renameSwitchInput.
juce::var NodeEditBridge::handleRenameSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 3))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    const auto before = snapshotGraphTopology();
    if (! controller.renameSwitchInput (nodeId, portId, args[2].toString()))
        return juce::var (false);
    return graphwire::nodePatchToVar (controller, nodeId, before);
}

} // namespace loom
