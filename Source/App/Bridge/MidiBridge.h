#pragma once

#include "BridgeModule.h"
#include "../../Midi/MidiControllerHub.h"
#include "../../Midi/MidiMappingManager.h"

namespace loom
{

/*  External MIDI controllers: input device selection and hot-plug, the
    per-node PianoInput device, MIDI Learn capture, the mapping list and its
    depth/takeover/relative/momentary settings, and live routing of every
    incoming message to its mapped target. Owns the hub and the mapping
    manager; neither is ValueTree-backed, so a project change resyncs them. */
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
    // beginLearn's buttonMacro-target analogue - see
    // MidiMappingManager::beginLearnForButtonMacro. Args are (nodeId,
    // controlOutPortId), same shape as handleStartMidiLearnForSwitchInput.
    juce::var handleStartMidiLearnForButtonMacro (const juce::Array<juce::var>& args);

    // Read-only catalogue: every MidiControllerHub::getAvailableDevices()
    // entry (identifier + name), plus whichever identifier is currently
    // open (empty if none) and, as of M-MIDI.11, whichever identifier is
    // currently DESIRED (empty only if nothing has ever been requested, or
    // after an explicit "None" close) — see MidiControllerHub::
    // getDesiredDeviceIdentifier's own comment. Shared by the pull-based
    // bridge call below and the M-MIDI.11 push event
    // (pushMidiDeviceUpdateEvent) so both report the identical shape.
    juce::var buildMidiDeviceOptionsVar() const;
    juce::var handleGetMidiDeviceOptions() const;

    // Opens the requested identifier (empty string closes the device with
    // no replacement — the explicit "None" choice, distinct from a failed
    // open), persists the choice to AppSettings on success, and reports
    // { ok, error? } — same shape as handleSetAudioDeviceSettings, for the
    // same reason (a device can be unavailable, e.g. unplugged or already
    // claimed by another app).
    juce::var handleSetMidiInputDevice (const juce::Array<juce::var>& args);

    // PianoInput node's own device dropdown — needs args[0] (nodeId, number)
    // and args[1] (identifier, string). Straight through to
    // ProjectController::setPianoInputDevice; returns { ok, error? }, same
    // object shape as handleSetMidiInputDevice above. Deliberately separate
    // from that call: this opens a per-node juce::MidiInput, not the global
    // MidiControllerHub, and never touches AppSettings. No push event — the
    // store action refetches graph state on success, same as loadSample.
    juce::var handleSetPianoInputDevice (const juce::Array<juce::var>& args);

    // MidiOutput node's device dropdown, same args and result shape as
    // handleSetPianoInputDevice. Straight through to
    // ProjectController::setMidiOutputDevice.
    void handleSetMidiOutputDevice (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete);

    // Shared by the constructor (restoring last session's persisted choice)
    // and handleSetMidiInputDevice (a live change from the Settings panel) —
    // same split applyAudioDeviceSettings established for audio.
    struct MidiDeviceApplyResult
    {
        bool ok = false;
        juce::String error;
    };
    MidiDeviceApplyResult applyMidiInputDevice (const juce::String& identifier, bool persistOnSuccess);

    // Restores last session's persisted MIDI device choice at startup,
    // replacing M-MIDI.1's temporary "open whatever's first" scaffold. No
    // fallback device is opened if the persisted identifier is empty or
    // fails to open — unlike audio, there's no sensible "default" MIDI
    // input to fall back to, and a silent MIDI input is a normal, common
    // state (most machines have no controller attached at all).
    void initialiseMidiDeviceFromSettings();

    // M-MIDI.8: ticks remaining before pushMidiControllerUpdateEvent reports
    // the toolbar LED as inactive again. Set to midiActivityHoldTicksMax by
    // drainAndProcessMidiControllerMessages whenever a drain is non-empty,
    // decremented once per tick by pushMidiControllerUpdateEvent itself. A
    // hold rather than a bare "any message this tick?" boolean: a single
    // note-on drained and reported within one 33ms tick would read as an
    // imperceptible flicker, not a visible blink - holding it lit for a
    // short, fixed window is the same problem BeatIndicator.tsx's pulse and
    // LevelTapProcessor's meter decay each solve, just as a plain tick-count
    // hold rather than an exponential decay, since this LED only needs an
    // on/off blink, not a graded intensity.
    static constexpr int midiActivityHoldTicksMax = 5; // ~167ms at 30Hz
    int midiActivityHoldTicks = 0;

    // --- M-MIDI.1/M-MIDI.3/M-MIDI.4: raw external MIDI controller input,
    // MIDI Learn capture, and jump-mode routing, backend only ---
    // Drains whatever MidiControllerHub has queued since the last tick,
    // logs each message (M-MIDI.1's original scope), and feeds each one
    // through midiMappingManager.handleMessage, which both lets an
    // in-progress MIDI Learn complete against it (M-MIDI.3) and delivers
    // any already-captured mapping's live value to its target
    // (M-MIDI.4, via the mappingTriggered callback wired up in the
    // constructor - see its own comment). Renamed from M-MIDI.1's original
    // drainAndLogMidiControllerMessages now that it does more than log -
    // see docs/agents/history.md's M-MIDI.3 row for the rename. Called from
    // the same 30Hz timerCallback as every other poll above. Which device
    // is open is a persisted, user-driven choice (M-MIDI.2, see
    // initialiseMidiDeviceFromSettings/handleSetMidiInputDevice) -
    // MidiControllerHub itself still has no opinion on which device to open.
    void drainAndProcessMidiControllerMessages();

    // Starts listening for the next CC/note/pitch-bend message to bind to
    // (nodeId, paramId) - see MidiMappingManager::beginLearn. Routing a
    // captured mapping's live value into its target is M-MIDI.4 (see the
    // mappingTriggered callback wired up in the constructor); this only
    // ever grows midiMappingManager's in-memory mapping list.
    juce::var handleStartMidiLearn (const juce::Array<juce::var>& args);

    // Post-M-MIDI.11 addition: handleStartMidiLearn's switchInput-target
    // analogue - see MidiMappingManager::beginLearnForSwitchInput. Args are
    // (nodeId, portId) rather than (nodeId, paramId).
    juce::var handleStartMidiLearnForSwitchInput (const juce::Array<juce::var>& args);

    // Cancels an in-progress learn with no mapping created. Always
    // succeeds, even if nothing was in progress.
    juce::var handleCancelMidiLearn();

    // Read-only snapshot of every mapping captured so far this session -
    // not yet persisted (M-MIDI.6). Each entry's own `id` (M-MIDI.5) is
    // what setMidiMappingAmount/setMidiMappingUnipolar below key on.
    juce::var handleGetMidiMappings() const;

    // Sets a captured mapping's bipolar depth/unipolar-bipolar toggle -
    // see MidiMappingManager::setMappingAmount/setMappingUnipolar and
    // ProjectController::syncMidiModulationRoutes (fired automatically via
    // MidiMappingManager::setMappingsChangedCallback, wired in the
    // constructor - not called directly from either handler here).
    juce::var handleSetMidiMappingAmount (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingUnipolar (const juce::Array<juce::var>& args);

    // M-MIDI.6: the live-preview counterpart to handleSetMidiMappingAmount,
    // same setEdgeAmount/previewEdgeAmount split - calls MidiMappingManager::
    // previewMappingAmount (updates the value, no mappingsChanged, no
    // ProjectState write) then explicitly resyncs ModulationRouter itself,
    // since previewMappingAmount deliberately skips the callback that would
    // normally do that.
    juce::var handlePreviewMidiMappingAmount (const juce::Array<juce::var>& args);

    // Both are discrete, commit-only choices (a 3-way mode, a boolean
    // toggle), not drag gestures - neither needs a live-preview counterpart
    // the way handleSetMidiMappingAmount's amount does. Thin wrappers over
    // MidiMappingManager::setMappingTakeoverMode/setMappingRelative, same
    // "the mappingsChanged callback already wired in the constructor does
    // the resync-and-persist work" pattern handleSetMidiMappingAmount above
    // relies on.
    juce::var handleSetMidiMappingTakeoverMode (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingRelative (const juce::Array<juce::var>& args);
    juce::var handleSetMidiMappingMomentary (const juce::Array<juce::var>& args);

    // M-MIDI.7: the mapping panel's "✕" remove button and "Relearn" button -
    // thin wrappers over MidiMappingManager::removeMapping/beginRelearn.
    // Both fire mappingsChanged internally on a real change, which already
    // drives the resync-and-persist chain the constructor wires up - no
    // extra work needed here beyond the call itself.
    juce::var handleRemoveMidiMapping (const juce::Array<juce::var>& args);
    juce::var handleStartMidiRelearn (const juce::Array<juce::var>& args);

    // ~30Hz push, same shape as every other live-readout poll here (e.g.
    // pushLfoPhaseUpdateEvent): whether a learn is in progress and, if so,
    // which node/param it targets - lets a knob currently being learned
    // show a "listening" state and clear it the instant capture completes,
    // times out, or is cancelled. See ui/src/lib/knob/Knob.tsx's
    // `learning` prop.
    void pushMidiLearnStateEvent();

    // M-MIDI.8: the toolbar MIDI button's activity LED (ui/src/
    // TransportBar.tsx's MidiPanelButton) - whether a controller message
    // arrived recently, regardless of MIDI Learn state (unlike
    // pushMidiLearnStateEvent above, which only reflects an in-progress
    // capture). ~30Hz push, no diffing, same precedent as every other poll
    // here. `active` is held true for midiActivityHoldTicks after the most
    // recent message rather than only the single tick it arrived on - see
    // midiActivityHoldTicks's own comment for why a single-tick pulse
    // wouldn't reliably read as a blink.
    void pushMidiControllerUpdateEvent();

    // M-MIDI.11: fired from MidiControllerHub::setDeviceStateChangedCallback
    // whenever the OS reports a MIDI device-list change (hardware plugged or
    // unplugged) - event-driven, NOT part of the 30Hz timer poll every other
    // push* above is, since a device list changes rarely and enumerating
    // hardware 30 times a second for it would be pure waste. Reuses
    // buildMidiDeviceOptionsVar() so this event and getMidiDeviceOptions()
    // report the identical shape.
    void pushMidiDeviceUpdateEvent();

    // M-MIDI.6: rehydrates midiMappingManager's in-memory list from
    // whatever ProjectState currently holds, then explicitly resyncs
    // GraphModel's live MIDI-modulation routes from the result. Called
    // after every operation that can change ProjectState's MidiMapping
    // children out from under midiMappingManager without going through
    // its own mutators — handleUndo, handleRedo, a successful
    // handleLoadProject, and handleNewProject — since none of those touch
    // midiMappingManager directly (it isn't ValueTree-backed, see its own
    // class comment) the way projectState.loadInto() already keeps
    // GraphModel itself in sync.
    void resyncMidiMappingsFromProjectState();

    // M-MIDI.1: machine-level hardware I/O, owned here, not by
    // ProjectController, same split as the audio deviceManager -
    // see MidiControllerHub's own class comment. Which device is open is
    // persisted in AppSettings (M-MIDI.2, appSettings.
    // getMidiInputDeviceIdentifier/setMidiInputDeviceIdentifier), mirroring
    // the persisted audio output/input device names.
    MidiControllerHub midiControllerHub;

    // M-MIDI.3: the in-memory MIDI Learn capture list and single global
    // learn session - see MidiMappingManager's own class comment for why
    // this one (unlike midiControllerHub above) needs no RT-safety
    // machinery at all. Not persisted (M-MIDI.6), not yet routed anywhere
    // (M-MIDI.4).
    MidiMappingManager midiMappingManager;

    JUCE_DECLARE_NON_COPYABLE (MidiBridge)
};

} // namespace loom
