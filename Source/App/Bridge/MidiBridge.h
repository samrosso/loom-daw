#pragma once

#include "BridgeModule.h"
#include "../../Midi/MidiControllerHub.h"
#include "../../Midi/MidiMappingManager.h"

#include <map>

namespace loom
{

/*  External MIDI: devices, hot-plug, Learn, mappings and routing.
    Owns the hub and mapping manager.
    Neither is ValueTree-backed, so project changes resync them. */
class MidiBridge final : public BridgeModule
{
public:
    explicit MidiBridge (BridgeContext& context);

    void registerFunctions (NativeFunctionRegistrar&) override;
    void tick (BridgeTick&) override;
    void projectChanged (ProjectChange) override;

    // Restores last session's input device and starts watching for hot-plug.
    void start();

private:
    // Args: `(nodeId, controlOutPortId)`.
    juce::var handleStartMidiLearnForButtonMacro (const juce::Array<juce::var>& args);

    // Args: `(nodeId, pad)`.
    juce::var handleStartMidiLearnForDrumPad (const juce::Array<juce::var>& args);

    // Available devices plus open and desired identifiers.
    // Shared by the pull call and the push event.
    juce::var buildMidiDeviceOptionsVar() const;
    juce::var handleGetMidiDeviceOptions() const;

    // Empty string means "None". Persists on success.
    // Returns { ok, error? }: a device can be unavailable.
    juce::var handleSetMidiInputDevice (const juce::Array<juce::var>& args);

    // `(nodeId, identifier)`. Returns { ok, error? }.
    // Per-node input, never the global hub or AppSettings.
    // No push: the store refetches graph state.
    juce::var handleSetPianoInputDevice (const juce::Array<juce::var>& args);

    // Same args and result as handleSetPianoInputDevice.
    void handleSetMidiOutputDevice (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Shared by startup restore and the Settings panel.
    struct MidiDeviceApplyResult
    {
        bool ok = false;
        juce::String error;
    };
    MidiDeviceApplyResult applyMidiInputDevice (const juce::String& identifier, bool persistOnSuccess);

    // No fallback device: no MIDI input is a normal state.
    void initialiseMidiDeviceFromSettings();

    // LED hold. One tick of light would be invisible.
    static constexpr int midiActivityHoldTicksMax = 5; // ~167ms at 30Hz
    int midiActivityHoldTicks = 0;

    // --- Raw controller input, MIDI Learn and routing ---
    // Drains the hub's queue and feeds the mapping manager.
    // Runs on arrival, and from the 30Hz tick.
    void drainAndProcessMidiControllerMessages();

    // Held for the tick: CC floods stay 30Hz.
    std::map<std::pair<NodeId, uint32_t>, float> pendingParamChanges;

    // Learns the next message for `(nodeId, paramId)`.
    juce::var handleStartMidiLearn (const juce::Array<juce::var>& args);

    // Args are `(nodeId, portId)`.
    juce::var handleStartMidiLearnForSwitchInput (const juce::Array<juce::var>& args);

    // Always succeeds.
    juce::var handleCancelMidiLearn();

    // Snapshot of all mappings, keyed by `id`.
    juce::var handleGetMidiMappings() const;

    // Resync happens via the mappingsChanged callback.
    juce::var handleSetMidiMappingAmount (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingUnipolar (const juce::Array<juce::var>& args);

    // Live preview: no ProjectState write.
    // Resyncs ModulationRouter itself, as no callback fires.
    juce::var handlePreviewMidiMappingAmount (const juce::Array<juce::var>& args);

    // Discrete choices, so no preview variant.
    juce::var handleSetMidiMappingTakeoverMode (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingRelative (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingMomentary (const juce::Array<juce::var>& args);

    // The mapping panel's remove and Relearn buttons.
    juce::var handleRemoveMidiMapping (const juce::Array<juce::var>& args);
    juce::var handleStartMidiRelearn (const juce::Array<juce::var>& args);

    // Learn state, so the learning knob shows "listening".
    void pushMidiLearnStateEvent();

    // Toolbar activity LED, regardless of Learn state.
    void pushMidiControllerUpdateEvent();

    // Event-driven, not polled: device lists rarely change.
    void pushMidiDeviceUpdateEvent();

    // Rehydrates mappings from ProjectState and resyncs routes.
    // Call after undo, redo, load and new project.
    // The manager is not ValueTree-backed.
    void resyncMidiMappingsFromProjectState();

    // Machine-level hardware I/O. The device choice lives in AppSettings.
    MidiControllerHub midiControllerHub;

    // Captured mappings and the single learn session.
    MidiMappingManager midiMappingManager;

    JUCE_DECLARE_NON_COPYABLE (MidiBridge)
};

} // namespace loom
