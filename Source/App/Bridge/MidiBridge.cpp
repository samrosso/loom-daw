#include "MidiBridge.h"
#include "BridgeArgs.h"
#include "../../Nodes/ButtonMacroButtonProcessor.h"

namespace loom
{

using namespace bridge;

namespace
{
    // M-MIDI.3: MidiMapping::messageType -> the wire string ui/src/types.ts's
    // MidiMappingMessageType union expects. No matching FromString - nothing
    // decodes a mapping from JS yet (mappings are only ever created server-
    // side, via a captured MIDI Learn).
    juce::String midiMappingMessageTypeToString (MidiMappingMessageType type)
    {
        switch (type)
        {
            case MidiMappingMessageType::controllerChange: return "controllerChange";
            case MidiMappingMessageType::noteOn:            return "noteOn";
            case MidiMappingMessageType::noteOff:           return "noteOff";
            case MidiMappingMessageType::pitchBend:         return "pitchBend";
        }
        return "controllerChange";
    }

    // M-MIDI.9: MidiTakeoverMode <-> the wire string ui/src/types.ts's
    // MidiTakeoverMode union expects - unlike messageType above, this DOES
    // need a FromString: handleSetMidiMappingTakeoverMode below is a real
    // settable bridge function, not server-only state.
    juce::String midiTakeoverModeToString (MidiTakeoverMode mode)
    {
        switch (mode)
        {
            case MidiTakeoverMode::jump:   return "jump";
            case MidiTakeoverMode::pickup: return "pickup";
            case MidiTakeoverMode::scale:  return "scale";
        }
        return "jump";
    }

    MidiTakeoverMode midiTakeoverModeFromString (const juce::String& value)
    {
        if (value == "pickup") return MidiTakeoverMode::pickup;
        if (value == "scale")  return MidiTakeoverMode::scale;
        return MidiTakeoverMode::jump;
    }

    // Post-M-MIDI.11 addition: MidiMappingTargetKind -> the wire string
    // ui/src/types.ts's MidiMappingTargetKind union expects. No FromString -
    // same "server-decided, never decoded from JS" reasoning
    // midiMappingMessageTypeToString's own comment gives (which begin*
    // method fired decides this, not a settable field).
    juce::String midiMappingTargetKindToString (MidiMappingTargetKind kind)
    {
        switch (kind)
        {
            case MidiMappingTargetKind::param:       return "param";
            case MidiMappingTargetKind::switchInput: return "switchInput";
            case MidiMappingTargetKind::buttonMacro: return "buttonMacro";
        }
        return "param";
    }
}

MidiBridge::MidiBridge (BridgeContext& context)
    : BridgeModule (context)
{
    // M-MIDI.4/M-MIDI.5: fires synchronously from
    // drainAndProcessMidiControllerMessages()'s handleMessage() call
    // whenever an incoming message matches an already-captured mapping.
    // Which delivery mechanism applies is decided here, per message, by
    // checking the target's ParamDescriptor::stepped. This is the one place
    // in the MIDI Learn pipeline that needs both a live GraphModel
    // descriptor and both delivery paths, so neither MidiMappingManager
    // (Graph-agnostic by design) nor ProjectController's own methods are
    // the right place for it:
    //  - stepped (boolean/discrete) target: unchanged M-MIDI.4 jump path
    //    (applyMidiMappingValue). A stepped param can never be a real
    //    ModulationRouter target (GraphModel::setControlTarget's
    //    DSP-instability rule), so this is the only correct delivery, not a
    //    fallback. It has no other route back to the frontend, so this
    //    pushes param-changed itself.
    //  - continuous target: the M-MIDI.5 path
    //    (updateMidiMappingSourceValue), a real ModulationRouter route
    //    delivered on the next audio block. Needs no param-changed push:
    //    the router's liveValue cell already flows to the frontend via the
    //    modulation-update 30Hz poll
    //    (ProjectController::pollAllNodeState()'s modulation scan), the same
    //    purple-dot live-value channel a real Control-edge-modulated param
    //    uses. Pushing param-changed here too would be a redundant second
    //    source for the same value.
    // An unknown node/param (mapping outlived a removed node) resolves
    // `stepped` to false and falls through to updateMidiMappingSourceValue,
    // itself a safe no-op for a target with no live route.
    //
    // M-MIDI.9: the stepped branch looks up the full MidiMapping from
    // midiMappingManager.getMappings() before calling applyMidiMappingValue,
    // which needs mapping.relative/takeoverMode. This callback is the one
    // place that already has both a mappingId and cause to touch
    // midiMappingManager directly, so a small message-thread-only linear
    // scan here avoids widening the callback's signature for a field only
    // the stepped branch needs.
    //
    // Post-M-MIDI.11 addition: that scan now happens first, for every
    // mapping, so a switchInput-target mapping (see MidiMappingTargetKind)
    // is recognized and routed before either the stepped ParamDescriptor
    // lookup or updateMidiMappingSourceValue, both of which assume a real
    // targetParamId that a switchInput mapping never has (its live target is
    // targetPortId). Firing it just queues the mapped input the same way
    // MidiSwitchInputRow/AudioSwitchInputRow's click handler does.
    midiMappingManager.setMappingTriggeredCallback (
        [this] (MidiMappingId mappingId, NodeId nodeId, uint32_t paramId, float normalizedValue)
    {
        const MidiMapping* mapping = nullptr;
        for (const auto& m : midiMappingManager.getMappings())
            if (m.id == mappingId)
            {
                mapping = &m;
                break;
            }

        if (mapping == nullptr)
            return;

        if (mapping->targetKind == MidiMappingTargetKind::switchInput)
        {
            if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId))
            {
                if (desc->kind == NodeKind::MidiSwitch)
                    controller.queueMidiSwitchInput (nodeId, mapping->targetPortId);
                else if (nodeKindUsesAudioSwitchEngine (desc->kind))
                    controller.queueAudioSwitchInput (nodeId, mapping->targetPortId);
            }
            return;
        }

        // Button Macro addition: a buttonMacro-target mapping is always
        // momentary (see MidiMappingManager::handleMessage's capture-
        // completion branch), so for a noteOn/noteOff-captured mapping
        // `normalizedValue` here is already exactly 1.0 on press / 0.0 on
        // release, the same forced-exact-value contract M-MIDI.10's own
        // momentary path gives every noteOn/noteOff mapping. A CC-captured
        // mapping (a pressure-sensitive pad reporting a hit as a controller
        // value rather than a note) never goes through that forcing branch
        // though - handleMessage only forces momentary's exact 1.0/0.0 for
        // noteOn/noteOff types - so it arrives here as the raw normalized
        // CC value. Triggering on any nonzero value rather than requiring
        // >= 0.5 covers both cases uniformly and means the lightest hit
        // (velocity/CC value of 1) is enough to fire the button, not just a
        // hard one. Resolve the button id straight from targetPortId (the
        // button's Control Out port id - see
        // ButtonMacroButtonProcessor::buttonIdForPort's own comment) and
        // hand it straight to the live processor, exactly like holding the
        // on-screen button.
        if (mapping->targetKind == MidiMappingTargetKind::buttonMacro)
        {
            if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId); desc != nullptr
                && desc->kind == NodeKind::ButtonMacro)
            {
                const auto buttonId = ButtonMacroButtonProcessor::buttonIdForPort (mapping->targetPortId);
                controller.pressButtonMacroButton (nodeId, buttonId, normalizedValue > 0.0f);
            }
            return;
        }

        bool stepped = false;
        if (const auto* desc = controller.getGraphModel().getNodeDescriptor (nodeId))
            for (const auto& param : desc->params)
                if (param.id == paramId)
                {
                    stepped = param.stepped;
                    break;
                }

        if (stepped)
        {
            if (const auto value = controller.applyMidiMappingValue (*mapping, normalizedValue))
                ctx.pushParamChanged (nodeId, paramId, *value);
        }
        else
        {
            controller.updateMidiMappingSourceValue (mappingId, normalizedValue, nodeId, paramId);
        }
    });

    // M-MIDI.5/M-MIDI.6: whenever MidiMappingManager's mapping list changes
    // in a commit-worthy way (a capture, or an amount/unipolar edit via
    // setMidiMappingAmount/setMidiMappingUnipolar below, but not a
    // live-preview tick, which skips this callback), do two things from the
    // full current list: rebuild GraphModel's live modulation snapshot
    // (M-MIDI.5, see ProjectController::syncMidiModulationRoutes) and
    // persist the list to ProjectState as one undo step (M-MIDI.6, see
    // ProjectController::persistMidiMappings).
    midiMappingManager.setMappingsChangedCallback ([this]
    {
        const auto mappings = midiMappingManager.getMappings();
        controller.syncMidiModulationRoutes (mappings);
        controller.persistMidiMappings (mappings);
    });
}

void MidiBridge::start()
{
    // M-MIDI.2: restore last session's persisted MIDI input device choice,
    // replacing M-MIDI.1's temporary "open whatever's first" scaffold. A
    // machine with no MIDI hardware attached, or with nothing selected yet,
    // simply leaves the hub closed; isDeviceOpen()/getOpenDeviceIdentifier()
    // reflect that if queried.
    initialiseMidiDeviceFromSettings();

    // M-MIDI.11: starts watching for MIDI hardware being plugged/unplugged
    // mid-session. A disconnect closes the hub (isDeviceOpen() reflects it
    // immediately) and a matching reconnect reopens the same device
    // automatically. Either way the frontend's live device list
    // (Settings/the MIDI panel) is kept in sync via
    // pushMidiDeviceUpdateEvent, not left to refresh only on a manual
    // dropdown reopen. See MidiControllerHub::startWatchingForHotPlug for
    // why this is opt-in rather than automatic in its constructor.
    midiControllerHub.startWatchingForHotPlug();
    midiControllerHub.setDeviceStateChangedCallback ([this]
    {
        pushMidiDeviceUpdateEvent();
        // PianoInput nodes open their own juce::MidiInput instances, not the
        // hub's, but the hub's hot-plug watcher is the one OS device-list
        // subscription this app has, so a mid-session unplug/replug of a
        // Piano Input node's device is reconciled from here too. setDevice()
        // is idempotent, so this is cheap when nothing relevant changed. The
        // midi-device-update event above already carries the fresh list to
        // every open Piano Input node's dropdown.
        controller.refreshPianoInputDevices();
        // MIDI Output nodes too: the OS list change covers outputs as well.
        controller.refreshMidiOutputDevices();
    });
}

void MidiBridge::tick (BridgeTick& tick)
{
    drainAndProcessMidiControllerMessages();
    tick.mark ("midiControllerDrain");

    pushMidiControllerUpdateEvent();
    tick.mark ("midiControllerUpdate");

    pushMidiLearnStateEvent();
    tick.mark ("midiLearnState");
}

void MidiBridge::projectChanged (ProjectChange)
{
    resyncMidiMappingsFromProjectState();
}

void MidiBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getMidiDeviceOptions", this, &MidiBridge::handleGetMidiDeviceOptions);
    r.add ("setMidiInputDevice", this, &MidiBridge::handleSetMidiInputDevice);
    // PianoInput node's per-node device dropdown — independent of the global
    // MidiControllerHub call just above (see handleSetPianoInputDevice).
    r.add ("setPianoInputDevice", this, &MidiBridge::handleSetPianoInputDevice);
    r.add ("setMidiOutputDevice", this, &MidiBridge::handleSetMidiOutputDevice);
    r.add ("startMidiLearn", this, &MidiBridge::handleStartMidiLearn);
    // Post-M-MIDI.11 addition: beginLearn's switchInput-target analogue.
    r.add ("startMidiLearnForSwitchInput", this, &MidiBridge::handleStartMidiLearnForSwitchInput);
    // Button Macro addition: beginLearn's buttonMacro-target analogue.
    r.add ("startMidiLearnForButtonMacro", this, &MidiBridge::handleStartMidiLearnForButtonMacro);
    r.add ("cancelMidiLearn", this, &MidiBridge::handleCancelMidiLearn);
    r.add ("getMidiMappings", this, &MidiBridge::handleGetMidiMappings);
    r.add ("setMidiMappingAmount", this, &MidiBridge::handleSetMidiMappingAmount);
    r.add ("setMidiMappingUnipolar", this, &MidiBridge::handleSetMidiMappingUnipolar);
    r.add ("setMidiMappingTakeoverMode", this, &MidiBridge::handleSetMidiMappingTakeoverMode);
    r.add ("setMidiMappingRelative", this, &MidiBridge::handleSetMidiMappingRelative);
    r.add ("setMidiMappingMomentary", this, &MidiBridge::handleSetMidiMappingMomentary);
    r.add ("previewMidiMappingAmount", this, &MidiBridge::handlePreviewMidiMappingAmount);
    r.add ("removeMidiMapping", this, &MidiBridge::handleRemoveMidiMapping);
    r.add ("startMidiRelearn", this, &MidiBridge::handleStartMidiRelearn);
}

juce::var MidiBridge::buildMidiDeviceOptionsVar() const
{
    auto* obj = new juce::DynamicObject();

    juce::Array<juce::var> devices;
    for (const auto& info : MidiControllerHub::getAvailableDevices())
    {
        auto* device = new juce::DynamicObject();
        device->setProperty ("identifier", info.identifier);
        device->setProperty ("name", info.name);
        devices.add (juce::var (device));
    }
    obj->setProperty ("devices", devices);

    // MIDI Output nodes' dropdown. The Settings MIDI tab ignores it.
    juce::Array<juce::var> outputDevices;
    for (const auto& info : juce::MidiOutput::getAvailableDevices())
    {
        auto* device = new juce::DynamicObject();
        device->setProperty ("identifier", info.identifier);
        device->setProperty ("name", info.name);
        outputDevices.add (juce::var (device));
    }
    obj->setProperty ("outputDevices", outputDevices);
    obj->setProperty ("openIdentifier", midiControllerHub.getOpenDeviceIdentifier());
    // M-MIDI.11: see MidiControllerHub::getDesiredDeviceIdentifier's
    // comment. Lets the UI show "reconnecting" for a device that's
    // momentarily missing instead of a bare "None".
    obj->setProperty ("desiredIdentifier", midiControllerHub.getDesiredDeviceIdentifier());

    return juce::var (obj);
}

juce::var MidiBridge::handleGetMidiDeviceOptions() const
{
    return buildMidiDeviceOptionsVar();
}

juce::var MidiBridge::handleSetMidiInputDevice (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto result = applyMidiInputDevice (args[0].toString(), true);

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    if (! result.ok)
        obj->setProperty ("error", result.error);
    return juce::var (obj);
}

juce::var MidiBridge::handleSetPianoInputDevice (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto result = controller.setPianoInputDevice (nodeId, args[1].toString());

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("ok", result.ok);
    if (! result.ok)
        obj->setProperty ("error", result.error);
    return juce::var (obj);
}

void MidiBridge::handleSetMidiOutputDevice (const juce::Array<juce::var>& args, std::function<void (juce::var)> complete)
{
    if (! hasArgs (args, 2))
        return complete (juce::var (false));

    // Async: the device opens in the background, see
    // ProjectController::setMidiOutputDevice.
    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    controller.setMidiOutputDevice (nodeId, args[1].toString(), [complete] (ProjectController::MidiOutputDeviceResult result)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("ok", result.ok);
        if (result.superseded)
            obj->setProperty ("superseded", true);
        else if (! result.ok)
            obj->setProperty ("error", result.error);
        complete (juce::var (obj));
    });
}

MidiBridge::MidiDeviceApplyResult MidiBridge::applyMidiInputDevice (const juce::String& identifier, bool persistOnSuccess)
{
    if (identifier.isEmpty())
    {
        // The explicit "None" choice, distinct from a failed open, so it's
        // not reported as an error.
        midiControllerHub.closeDevice();
        if (persistOnSuccess)
            appSettings.setMidiInputDeviceIdentifier ({});
        return { true, {} };
    }

    if (! midiControllerHub.openDevice (identifier))
        return { false, "Could not open the selected MIDI input device." };

    if (persistOnSuccess)
        appSettings.setMidiInputDeviceIdentifier (identifier);

    return { true, {} };
}

void MidiBridge::initialiseMidiDeviceFromSettings()
{
    const auto identifier = appSettings.getMidiInputDeviceIdentifier();
    if (identifier.isEmpty())
        return;   // Nothing selected yet - leave the hub closed, no fallback device to guess at.

    // Don't re-persist: this is the load path, not a user-driven change,
    // same rationale as initialiseAudioDeviceFromSettings's call.
    const auto result = applyMidiInputDevice (identifier, false);
    if (! result.ok)
        juce::Logger::writeToLog ("MainComponent: could not restore saved MIDI input device \"" + identifier
                                  + "\" - leaving MIDI input closed.");
}

void MidiBridge::drainAndProcessMidiControllerMessages()
{
    // M-MIDI.8: arms the activity-LED hold below whenever this drain wasn't
    // empty. See pushMidiControllerUpdateEvent, called separately from
    // timerCallback, for where that hold gets reported/decremented.
    const auto deviceIdentifier = midiControllerHub.getOpenDeviceIdentifier();
    const auto messages = midiControllerHub.drainPendingMessages();
    if (! messages.empty())
        midiActivityHoldTicks = midiActivityHoldTicksMax;

    // Was previously logged per-message here, dropped after the perf pass
    // found it was the dominant cost of nearly every "PERF slow tick" (up to
    // 98% of the tick): a controller sending continuous CC (a knob sweep, a
    // held pad) drains many messages per 30Hz tick and each did a
    // synchronous juce::Logger::writeToLog call. See timerCallback's comment
    // for the instrumentation that caught this.
    for (const auto& message : messages)
        midiMappingManager.handleMessage (message, deviceIdentifier);
    midiMappingManager.checkLearnTimeout();
}

juce::var MidiBridge::handleStartMidiLearn (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto paramId = static_cast<uint32_t> (static_cast<int> (args[1]));
    midiMappingManager.beginLearn (nodeId, paramId);
    return juce::var (true);
}

// Post-M-MIDI.11 addition: handleStartMidiLearn's switchInput-target
// analogue. See MidiMappingManager::beginLearnForSwitchInput.
juce::var MidiBridge::handleStartMidiLearnForSwitchInput (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    midiMappingManager.beginLearnForSwitchInput (nodeId, portId);
    return juce::var (true);
}

juce::var MidiBridge::handleStartMidiLearnForButtonMacro (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    const auto portId = static_cast<PortId> (static_cast<int> (args[1]));
    midiMappingManager.beginLearnForButtonMacro (nodeId, portId);
    return juce::var (true);
}

juce::var MidiBridge::handleCancelMidiLearn()
{
    midiMappingManager.cancelLearn();
    return juce::var (true);
}

juce::var MidiBridge::handleGetMidiMappings() const
{
    juce::Array<juce::var> result;
    for (const auto& mapping : midiMappingManager.getMappings())
    {
        auto* obj = new juce::DynamicObject();
        // M-MIDI.5: `id` and `amount`/`unipolar`, the yellow depth
        // sub-knob's read/write target (see ui/src/nodes/DeviceNode.tsx's
        // ParamKnob). `id` is what setMidiMappingAmount/setMidiMappingUnipolar
        // below key on, not (targetNodeId, targetParamId): more than one
        // mapping can target the same param.
        obj->setProperty ("id", static_cast<int64_t> (mapping.id));
        obj->setProperty ("deviceIdentifier", mapping.deviceIdentifier);
        obj->setProperty ("channel", mapping.channel);
        obj->setProperty ("messageType", midiMappingMessageTypeToString (mapping.messageType));
        obj->setProperty ("number", mapping.number);
        obj->setProperty ("targetNodeId", static_cast<int64_t> (mapping.targetNodeId));
        obj->setProperty ("targetParamId", static_cast<int> (mapping.targetParamId));
        // Post-M-MIDI.11 addition: `targetKind`/`targetPortId`, which of
        // targetParamId above / targetPortId here is live for this mapping
        // (see MidiMappingTargetKind's comment). MidiPanel.tsx and the
        // switch-node input rows both read this to tell an ordinary param
        // mapping apart from a switch-input one.
        obj->setProperty ("targetKind", midiMappingTargetKindToString (mapping.targetKind));
        obj->setProperty ("targetPortId", static_cast<int> (mapping.targetPortId));
        obj->setProperty ("amount", static_cast<double> (mapping.amount));
        obj->setProperty ("unipolar", mapping.unipolar);
        // M-MIDI.9: `takeoverMode`/`relative`, what setMidiMappingTakeoverMode/
        // setMidiMappingRelative below write and what MidiPanel.tsx's
        // per-row stepped-target controls read. relativeAccumulated is
        // deliberately not exposed: runtime-only server-side state with no
        // frontend-facing meaning.
        obj->setProperty ("takeoverMode", midiTakeoverModeToString (mapping.takeoverMode));
        obj->setProperty ("relative", mapping.relative);
        // M-MIDI.10: `momentary` - what setMidiMappingMomentary below writes.
        obj->setProperty ("momentary", mapping.momentary);
        result.add (juce::var (obj));
    }
    return juce::var (result);
}

juce::var MidiBridge::handleSetMidiMappingAmount (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto amount = static_cast<float> (static_cast<double> (args[1]));
    midiMappingManager.setMappingAmount (mappingId, amount);
    return juce::var (true);
}

juce::var MidiBridge::handleSetMidiMappingUnipolar (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto unipolar = static_cast<bool> (args[1]);
    midiMappingManager.setMappingUnipolar (mappingId, unipolar);
    return juce::var (true);
}

juce::var MidiBridge::handlePreviewMidiMappingAmount (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto amount = static_cast<float> (static_cast<double> (args[1]));

    midiMappingManager.previewMappingAmount (mappingId, amount);
    controller.syncMidiModulationRoutes (midiMappingManager.getMappings());
    return juce::var (true);
}

juce::var MidiBridge::handleSetMidiMappingTakeoverMode (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto mode = midiTakeoverModeFromString (args[1].toString());
    midiMappingManager.setMappingTakeoverMode (mappingId, mode);
    return juce::var (true);
}

juce::var MidiBridge::handleSetMidiMappingRelative (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto relative = static_cast<bool> (args[1]);
    midiMappingManager.setMappingRelative (mappingId, relative);
    return juce::var (true);
}

juce::var MidiBridge::handleSetMidiMappingMomentary (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    const auto momentary = static_cast<bool> (args[1]);
    midiMappingManager.setMappingMomentary (mappingId, momentary);
    return juce::var (true);
}

juce::var MidiBridge::handleRemoveMidiMapping (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    midiMappingManager.removeMapping (mappingId);
    return juce::var (true);
}

juce::var MidiBridge::handleStartMidiRelearn (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 1))
        return juce::var (false);

    const auto mappingId = static_cast<uint32_t> (static_cast<int64_t> (args[0]));
    midiMappingManager.beginRelearn (mappingId);
    return juce::var (true);
}

void MidiBridge::pushMidiLearnStateEvent()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("active", midiMappingManager.isLearning());
    if (midiMappingManager.isLearning())
    {
        obj->setProperty ("targetNodeId", static_cast<int64_t> (midiMappingManager.getLearnTargetNodeId()));
        obj->setProperty ("targetParamId", static_cast<int> (midiMappingManager.getLearnTargetParamId()));
        // Post-M-MIDI.11 addition: lets MidiSwitchInputRow/AudioSwitchInputRow
        // (and MidiPanel.tsx) tell a switchInput learn session apart from an
        // ordinary param one, and which port it's listening for.
        obj->setProperty ("targetKind", midiMappingTargetKindToString (midiMappingManager.getLearnTargetKind()));
        obj->setProperty ("targetPortId", static_cast<int> (midiMappingManager.getLearnTargetPortId()));

        // M-MIDI.7: only present for a re-learn (see
        // MidiMappingManager::getRelearnMappingId's comment). Lets the
        // mapping panel highlight the specific row being rebound, distinct
        // from a brand-new-mapping capture's target-knob-only "listening"
        // ring.
        if (const auto relearnId = midiMappingManager.getRelearnMappingId(); relearnId != invalidMidiMappingId)
            obj->setProperty ("relearnMappingId", static_cast<int64_t> (relearnId));
    }

    // M-MIDI.11: only meaningful, and only ever set, right after a session
    // ends with `active` going back to false. Present regardless of the
    // `active` check above (it's specifically about a session that's no
    // longer active) and cleared by MidiMappingManager the moment the next
    // learn session begins. See getLastCaptureConflictMappingId's comment.
    if (const auto conflictId = midiMappingManager.getLastCaptureConflictMappingId(); conflictId != invalidMidiMappingId)
        obj->setProperty ("conflictMappingId", static_cast<int64_t> (conflictId));

    pushEvent ("midi-learn-state", juce::var (obj));
}

void MidiBridge::pushMidiControllerUpdateEvent()
{
    const bool active = midiActivityHoldTicks > 0;
    if (active)
        --midiActivityHoldTicks;

    auto* obj = new juce::DynamicObject();
    obj->setProperty ("active", active);
    pushEvent ("midi-controller-update", juce::var (obj));
}

void MidiBridge::pushMidiDeviceUpdateEvent()
{
    pushEvent ("midi-device-update", buildMidiDeviceOptionsVar());
}

void MidiBridge::resyncMidiMappingsFromProjectState()
{
    midiMappingManager.restoreMappings (controller.loadPersistedMidiMappings());
    controller.syncMidiModulationRoutes (midiMappingManager.getMappings());
}

} // namespace loom
