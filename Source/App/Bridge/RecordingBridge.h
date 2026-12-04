#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Record arming and the three recording nodes.
    Their 30Hz readouts live in LiveStateBridge. */
class RecordingBridge final : public BridgeModule
{
public:
    explicit RecordingBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Ctrl+click record arm. See ProjectController::armRecordAtNextBar.
    juce::var handleArmRecordAtNextBar (const juce::Array<juce::var>& args);
    // Ctrl+click Mixer Mute. See ProjectController::setMuteAtNextBar.
    juce::var handleSetMuteAtNextBar (const juce::Array<juce::var>& args);

    // Pulled, not part of the 30Hz push.
    juce::var handleGetRecorderWaveform (const juce::Array<juce::var>& args);

    // Take-history pull.
    juce::var handleGetRecorderTakeHistory (const juce::Array<juce::var>& args);

    // Save chooser, then copy. The real path never crosses.
    void handleExportRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Take-history pull.
    juce::var handleGetMidiRecorderTakeHistory (const juce::Array<juce::var>& args);

    // Take to new PianoRoll node.
    juce::var handleCreatePianoRollFromMidiRecorderTake (const juce::Array<juce::var>& args);

    // Writes the take as a MIDI file. Async.
    void handleExportMidiRecorderTake (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Live waveform pull.
    juce::var handleGetResamplerWaveform (const juce::Array<juce::var>& args);

    // A stored section's peaks, `(nodeId, index, buckets)`.
    juce::var handleGetResamplerSectionWaveform (const juce::Array<juce::var>& args);

    // Upstream latency in ms, seeding the "Auto" button.
    juce::var handleGetResamplerAutoStartOffset (const juce::Array<juce::var>& args);

    // Selects the playable section. Decodes on message thread.
    juce::var handleSetResamplerSection (const juce::Array<juce::var>& args);

    // Removes the entry only. The WAV stays on disk.
    juce::var handleDeleteResamplerSection (const juce::Array<juce::var>& args);

    // Renames a section. See ProjectController::renameResamplerSection.
    juce::var handleRenameResamplerSection (const juce::Array<juce::var>& args);

    // Fires or releases the voice. Bypasses params and undo.
    juce::var handleTriggerResamplerPlayback (const juce::Array<juce::var>& args);

    // replace=true converts, false copies. Returns 0 on failure.
    juce::var handleConvertResamplerToSampler (const juce::Array<juce::var>& args);

    // Save chooser, then copy. Async.
    void handleExportResamplerSection (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Separate choosers, so browses can't clobber.
    std::unique_ptr<juce::FileChooser> recorderExportChooser;

    // Same reason.
    std::unique_ptr<juce::FileChooser> midiRecorderExportChooser;

    // Same reason.
    std::unique_ptr<juce::FileChooser> resamplerExportChooser;

    JUCE_DECLARE_NON_COPYABLE (RecordingBridge)
};

} // namespace loom
