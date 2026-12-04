#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Edits one node kind owns: Tunnel, Note, Meter and PianoRoll boxes, Mixer
    inputs, AudioLoop tracks, Math/Macro/Button Macro knobs and buttons,
    PianoRoll notes and MIDI file import/export, Sequencer steps, MIDI and
    Audio Switch inputs, CurveLfo points, the Oscillator's drawn waveform,
    and tempo-free per-node structure in general. */
class NodeEditBridge final : public BridgeModule
{
public:
    explicit NodeEditBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Tunnel In/Out - see ProjectController::setTunnelChannel/
    // renameTunnelChannel/setTunnelKind.
    juce::var handleSetTunnelChannel (const juce::Array<juce::var>& args);
    juce::var handleRenameTunnelChannel (const juce::Array<juce::var>& args);
    juce::var handleSetTunnelKind (const juce::Array<juce::var>& args);

    // Note: annotation text/style/size — see ProjectController::setNoteText/
    // setNoteStyle/setNoteSize for the false-return contract.
    juce::var handleSetNoteText (const juce::Array<juce::var>& args);
    juce::var handleSetNoteStyle (const juce::Array<juce::var>& args);
    juce::var handleSetNoteSize (const juce::Array<juce::var>& args);

    // Meter: box resize — see ProjectController::setMeterSize for the
    // false-return contract.
    juce::var handleSetMeterSize (const juce::Array<juce::var>& args);
    juce::var handleResetMeterLoudness (const juce::Array<juce::var>& args);

    // PianoRoll: box resize and note grid scroll. See ProjectController::
    // setPianoRollSize/setPianoRollScroll for the false-return contract.
    juce::var handleSetPianoRollSize (const juce::Array<juce::var>& args);
    juce::var handleSetPianoRollScroll (const juce::Array<juce::var>& args);

    // Any kind: the editor panel's view-state string. See
    // ProjectController::setEditorView.
    juce::var handleSetEditorView (const juce::Array<juce::var>& args);

    // Explicit +/- input buttons pass — see ProjectController::
    // addMixerInput/removeMixerInput for what each refuses.
    juce::var handleAddMixerInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMixerInput (const juce::Array<juce::var>& args);

    // Renames a Mixer audio input's own port label — see
    // ProjectController::renameMixerInput.
    juce::var handleRenameMixerInput (const juce::Array<juce::var>& args);

    // Explicit "+ Add Track"/"✕ Remove Track" buttons — see
    // ProjectController::addAudioLoopTrack/removeAudioLoopTrack for what
    // each refuses.
    juce::var handleAddAudioLoopTrack (const juce::Array<juce::var>& args);
    juce::var handleRemoveAudioLoopTrack (const juce::Array<juce::var>& args);

    // Overlay editor (AudioLoopEditor.tsx): replaces a node's whole track/
    // clip arrangement — see ProjectController::setAudioLoopTracks. Args:
    // nodeId, tracks (array of { clips: [{samplePath, startBeat,
    // lengthBeats, sourceOffsetSeconds}, ...] }), loopLengthBeats.
    juce::var handleSetAudioLoopTracks (const juce::Array<juce::var>& args);

    // --- Macro node — see ProjectController::addMacroKnob/removeMacroKnob/
    // renameMacroKnob/renameMacroNode's own doc comments. ---
    juce::var handleAddMacroKnob (const juce::Array<juce::var>& args);

    // Math node - see ProjectController::addMathInput/removeMathInput.
    juce::var handleAddMathInput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMathInput (const juce::Array<juce::var>& args);

    // MIDI Splitter - see ProjectController::addMidiSplitterOutput/
    // removeMidiSplitterOutput. Both answer a node patch or false.
    juce::var handleAddMidiSplitterOutput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMidiSplitterOutput (const juce::Array<juce::var>& args);
    juce::var handleRemoveMacroKnob (const juce::Array<juce::var>& args);
    juce::var handleRenameMacroKnob (const juce::Array<juce::var>& args);
    juce::var handleRenameMacroNode (const juce::Array<juce::var>& args);

    // --- Button Macro node — see ProjectController::addButtonMacroButton/
    // removeButtonMacroButton/renameButtonMacroButton/pressButtonMacroButton's
    // own doc comments. ---
    juce::var handleAddButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handleRemoveButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handleRenameButtonMacroButton (const juce::Array<juce::var>& args);
    juce::var handlePressButtonMacroButton (const juce::Array<juce::var>& args);

    juce::var handleSetPianoRollNotes (const juce::Array<juce::var>& args);
    // Piano Roll v2 phase 2: audition and step input, see ProjectController.
    juce::var handlePreviewPianoRollNote (const juce::Array<juce::var>& args);
    juce::var handleSetPianoRollLanes (const juce::Array<juce::var>& args);
    juce::var handleReleasePianoRollPreviews (const juce::Array<juce::var>& args);
    juce::var handleTakePianoRollInputNotes (const juce::Array<juce::var>& args);

    // Piano roll MIDI import/export — async, same FileChooser-then-complete
    // shape as handleLoadSample/handleExportRecorderTake, not the synchronous
    // handleSetPianoRollNotes above (this one owns a real file dialog, not
    // just a var round trip). Import takes an optional path that skips the
    // dialog, for a file dropped onto the editor.
    void handleImportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    void handleExportPianoRollMidi (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);
    juce::var handleSetSequencerSteps (const juce::Array<juce::var>& args);
    juce::var handleSetSequencerRate (const juce::Array<juce::var>& args);

    // Drum Pattern and Drum Kit, see ProjectControllerDrumKit.cpp. The pad
    // edits return a NodePatch, or false on refusal.
    juce::var handleSetDrumPatternSteps (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPatternRate (const juce::Array<juce::var>& args);
    juce::var handleLoadDrumPadSample (const juce::Array<juce::var>& args);
    juce::var handleLoadDrumPadSamples (const juce::Array<juce::var>& args);
    juce::var handleClearDrumPad (const juce::Array<juce::var>& args);
    juce::var handleRenameDrumPad (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPadReverse (const juce::Array<juce::var>& args);
    juce::var handleSetDrumPadOutput (const juce::Array<juce::var>& args);
    juce::var handleAuditionDrumPad (const juce::Array<juce::var>& args);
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

    // PianoRoll MIDI import/export (handleImportPianoRollMidi/
    // handleExportPianoRollMidi) — same lifetime rationale, and a separate
    // member per direction so a rapid import-then-export (or vice versa)
    // can't clobber an in-flight browse of the other kind.
    std::unique_ptr<juce::FileChooser> midiImportChooser;
    std::unique_ptr<juce::FileChooser> midiExportChooser;

    JUCE_DECLARE_NON_COPYABLE (NodeEditBridge)
};

} // namespace loom
