#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Edits specific to one node kind. */
class NodeEditBridge final : public BridgeModule
{
public:
    explicit NodeEditBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Tunnel In and Out.
    juce::var handleSetTunnelChannel (const juce::Array<juce::var>& args);
    juce::var handleRenameTunnelChannel (const juce::Array<juce::var>& args);
    juce::var handleSetTunnelKind (const juce::Array<juce::var>& args);

    // Note text, style and size.
    juce::var handleSetNoteText (const juce::Array<juce::var>& args);
    juce::var handleSetNoteStyle (const juce::Array<juce::var>& args);
    juce::var handleSetNoteSize (const juce::Array<juce::var>& args);

    // Meter box resize.
    juce::var handleSetMeterSize (const juce::Array<juce::var>& args);
    juce::var handleResetMeterLoudness (const juce::Array<juce::var>& args);

    // PianoRoll box size and grid scroll.
    juce::var handleSetPianoRollSize (const juce::Array<juce::var>& args);
    juce::var handleSetPianoRollScroll (const juce::Array<juce::var>& args);

    // Any kind: the editor's view-state string.
    juce::var handleSetEditorView (const juce::Array<juce::var>& args);

    // Explicit input buttons.
    juce::var handleAddMixerInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMixerInput (const juce::Array<juce::var>& args);

    // Renames a Mixer input's port label.
    juce::var handleRenameMixerInput (const juce::Array<juce::var>& args);

    // Add and remove AudioLoop tracks.
    juce::var handleAddAudioLoopTrack (const juce::Array<juce::var>& args);
    juce::var handleRemoveAudioLoopTrack (const juce::Array<juce::var>& args);

    // Replaces the whole track arrangement.
    // Args: `(nodeId, tracks, loopLengthBeats)`.
    juce::var handleSetAudioLoopTracks (const juce::Array<juce::var>& args);

    // --- Macro node ---
    juce::var handleAddMacroKnob (const juce::Array<juce::var>& args);

    // Math node inputs.
    juce::var handleAddMathInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMathInput (const juce::Array<juce::var>& args);

    // MIDI Splitter outputs. Node patch or false.
    juce::var handleAddMidiSplitterOutput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMidiSplitterOutput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMacroKnob (const juce::Array<juce::var>& args);
    juce::var handleRenameMacroKnob (const juce::Array<juce::var>& args);
    juce::var handleRenameMacroNode (const juce::Array<juce::var>& args);

    // --- Button Macro node ---
    juce::var handleAddButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handleRemoveButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handleRenameButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handlePressButtonMacroButton (const juce::Array<juce::var>& args);

    juce::var handleSetPianoRollNotes (const juce::Array<juce::var>& args);
    // Audition and step input.
    juce::var handlePreviewPianoRollNote (const juce::Array<juce::var>& args);
    juce::var handleSetPianoRollLanes (const juce::Array<juce::var>& args);
    juce::var handleReleasePianoRollPreviews (const juce::Array<juce::var>& args);
    juce::var handleTakePianoRollInputNotes (const juce::Array<juce::var>& args);

    // MIDI import and export, async with a file dialog.
    // Import takes an optional path that skips it.
    void handleImportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleExportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    juce::var handleSetSequencerSteps (const juce::Array<juce::var>& args);
    juce::var handleSetSequencerRate (const juce::Array<juce::var>& args);

    // Drum Pattern and Kit. Pad edits return NodePatch or false.
    juce::var handleSetDrumPatternSteps (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPatternRate (const juce::Array<juce::var>& args);
    juce::var handleLoadDrumPadSample (const juce::Array<juce::var>& args);
    juce::var handleLoadDrumPadSamples (const juce::Array<juce::var>& args);
    juce::var handleClearDrumPad (const juce::Array<juce::var>& args);
    juce::var handleRenameDrumPad (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPadReverse (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPadOutput (const juce::Array<juce::var>& args);
    juce::var handleAuditionDrumPad (const juce::Array<juce::var>& args);

    // Drum Synth. setDrumSynthType returns a NodePatch or false.
    juce::var handleSetDrumSynthType (const juce::Array<juce::var>& args);
    juce::var handleAuditionDrumSynth (const juce::Array<juce::var>& args);
    // Chord Learn: -1 main, 0..7 slot. Returns the armed target, -2 off.
    juce::var handleArmChordLearn (const juce::Array<juce::var>& args);
    // { durationMs, peaks }: min, max, rms per column.
    juce::var handleRenderDrumSynthPreview (const juce::Array<juce::var>& args);
    juce::var handleSetMidiSwitchState (const juce::Array<juce::var>& args);
    juce::var handleSetCurveLfoPoints (const juce::Array<juce::var>& args);
    juce::var handleSetOscillatorWaveform (const juce::Array<juce::var>& args);
    juce::var handleSetSaturationCurve (const juce::Array<juce::var>& args);
    juce::var handleGetSaturationModeACurve (const juce::Array<juce::var>& args);
    juce::var handleQueueMidiSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleAddMidiSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMidiSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleSetAudioSwitchState (const juce::Array<juce::var>& args);
    juce::var handleQueueAudioSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleAddAudioSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveAudioSwitchInput (const juce::Array<juce::var>& args);
    juce::var handleRenameSwitchInput (const juce::Array<juce::var>& args);

    // One chooser per direction, so browses can't clobber.
    std::unique_ptr<juce::FileChooser> midiImportChooser;
    std::unique_ptr<juce::FileChooser> midiExportChooser;

    JUCE_DECLARE_NON_COPYABLE (NodeEditBridge)
};

} // namespace loom
