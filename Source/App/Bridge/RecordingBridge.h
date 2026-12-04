#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Record arming plus the Recorder, MidiRecorder and Resampler nodes:
    live waveform pulls, take history, take/section export and the
    Resampler's section navigation, trigger and convert-to-Sampler. Their
    30Hz readouts are LiveStateBridge's. */
class RecordingBridge final : public BridgeModule
{
public:
    explicit RecordingBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Ctrl+click record arm - see ProjectController::armRecordAtNextBar.
    juce::var handleArmRecordAtNextBar (const juce::Array<juce::var>& args);
    // Ctrl+click Mixer Mute - see ProjectController::setMuteAtNextBar.
    juce::var handleSetMuteAtNextBar (const juce::Array<juce::var>& args);

    // Live waveform pull — see ProjectController::getRecorderWaveform's own
    // comment for why this is a pull, not part of the 30Hz recorder-state
    // push. Synchronous, same rationale handleGetSampleWaveformWindow gives.
    juce::var handleGetRecorderWaveform (const juce::Array<juce::var>& args);

    // Take-history pull — see ProjectController::getRecorderTakeHistory.
    // Synchronous, same rationale as the waveform pull just above.
    juce::var handleGetRecorderTakeHistory (const juce::Array<juce::var>& args);

    // Opens a native "save" chooser pre-filled with the take's own file
    // name, then copies that take's file to wherever the user picks — see
    // ProjectController::exportRecorderTake. Resolves (nodeId, takeIndex)
    // to an actual file entirely native-side, mirroring handleSaveProject's
    // exact shape; the take's real on-disk path never crosses the bridge,
    // only the export destination the user explicitly chose. Completes
    // asynchronously.
    void handleExportRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Take-history pull — see ProjectController::getMidiRecorderTakeHistory.
    juce::var handleGetMidiRecorderTakeHistory (const juce::Array<juce::var>& args);

    // Turns a historical take into a new PianoRoll node — see
    // ProjectController::createPianoRollFromMidiRecorderTake. Synchronous.
    juce::var handleCreatePianoRollFromMidiRecorderTake (const juce::Array<juce::var>& args);

    // Opens a native "save" chooser pre-filled with "Take N.mid", then
    // writes that take as a Standard MIDI File wherever the user picks —
    // see ProjectController::exportMidiRecorderTake. Same shape as
    // handleExportRecorderTake just above. Completes asynchronously.
    void handleExportMidiRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Live waveform pull — see ProjectController::getResamplerWaveform's own
    // comment. Synchronous, same rationale handleGetRecorderWaveform gives.
    juce::var handleGetResamplerWaveform (const juce::Array<juce::var>& args);

    // A STORED section's decoded peaks (nodeId, index, buckets) — what the
    // node draws once a capture is finished; see
    // ProjectController::getResamplerSectionWaveform. Shares
    // getSampleWaveformWindow's own return shape.
    juce::var handleGetResamplerSectionWaveform (const juce::Array<juce::var>& args);

    // The upstream audio latency at this node's Audio In, in ms — what the
    // node's "Auto" button next to Start Offset seeds from. See
    // ProjectController::getResamplerAutoStartOffsetMs.
    juce::var handleGetResamplerAutoStartOffset (const juce::Array<juce::var>& args);

    // Selects section `index` as the currently playable one — see
    // ProjectController::setResamplerSection. Synchronous (the decode is
    // small, message-thread, user-triggered — same "rare, one-shot" cost
    // precedent SamplerProcessor.h's own DESIGN NOTE accepts for loadSample).
    juce::var handleSetResamplerSection (const juce::Array<juce::var>& args);

    // Removes a section's descriptor entry, leaving its WAV on disk — see
    // ProjectController::deleteResamplerSection.
    juce::var handleDeleteResamplerSection (const juce::Array<juce::var>& args);

    // Renames a section — see ProjectController::renameResamplerSection.
    juce::var handleRenameResamplerSection (const juce::Array<juce::var>& args);

    // Fires (on=true) or releases (on=false) the live playback voice
    // directly, bypassing the param/undo system entirely — see
    // ProjectController::triggerResamplerPlayback and
    // ResamplerPlaybackProcessor::triggerFromUi's own comment.
    juce::var handleTriggerResamplerPlayback (const juce::Array<juce::var>& args);

    // "Convert to Sampler" (replace=true) / "Copy to Sampler" (replace=false)
    // — see ProjectController::convertResamplerToSampler. Returns the new
    // Sampler node's id (0/invalidNodeId on failure).
    juce::var handleConvertResamplerToSampler (const juce::Array<juce::var>& args);

    // Opens a native "save" chooser pre-filled with the section's own file
    // name, then copies that section's file to wherever the user picks —
    // see ProjectController::exportResamplerSection. Same shape as
    // handleExportRecorderTake above. Completes asynchronously.
    void handleExportResamplerSection (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Recorder take export (handleExportRecorderTake) — same lifetime
    // rationale as every other chooser here: a separate member so this
    // browse can't clobber (or be clobbered by) any in-flight one above.
    std::unique_ptr<juce::FileChooser> recorderExportChooser;

    // MidiRecorder take export (handleExportMidiRecorderTake) — same
    // lifetime rationale as recorderExportChooser just above.
    std::unique_ptr<juce::FileChooser> midiRecorderExportChooser;

    // Resampler section export (handleExportResamplerSection) — same
    // lifetime rationale as recorderExportChooser just above.
    std::unique_ptr<juce::FileChooser> resamplerExportChooser;

    JUCE_DECLARE_NON_COPYABLE (RecordingBridge)
};

} // namespace loom
