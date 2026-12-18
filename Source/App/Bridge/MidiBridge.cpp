#include "MidiBridge.h"
#include "BridgeArgs.h"
#include "../../Nodes/ButtonMacroButtonProcessor.h"

namespace loom
{

using namespace bridge;

namespace
{
    // Wire string for ui/src/types.ts. Never decoded from JS.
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

    // Wire strings both ways: takeover mode is settable.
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

    // Wire string only. The server decides this.
    juce::String midiMappingTargetKindToString (MidiMappingTargetKind kind)
    {
        switch (kind)
        {
            case MidiMappingTargetKind::param:       return "param";
            case MidiMappingTargetKind::switchInput: return "switchInput";
            case MidiMappingTargetKind::buttonMacro: return "buttonMacro";
            case MidiMappingTargetKind::drumPad:     return "drumPad";
        }
        return "param";
    }
}

MidiBridge::MidiBridge (BridgeContext& context)
    : BridgeModule (context)
{
    // Waiting for the tick would jitter pad hits.
    midiControllerHub.setMessagesArrivedCallback ([this] { drainAndProcessMidiControllerMessages(); });

    controller.setMidiMappingsRewrittenCallback (
        [this] { midiMappingManager.restoreMappings (controller.loadPersistedMidiMappings()); });

    // Fires when a message matches a captured mapping.
    // switchInput targets route first: they have no param.
    // stepped targets jump via applyMidiMappingValue.
    // They are never router targets, so queue param-changed here.
    // Continuous targets go through ModulationRouter.
    // The modulation-update poll reports those. Don't push twice.
    // A removed target resolves to a safe no-op.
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

        // CC pads send raw values, not exact 1 or 0.
        // Any nonzero fires, so the lightest hit works.
        // targetPortId resolves the button id.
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

        // The value is the velocity. Zero releases.
        if (mapping->targetKind == MidiMappingTargetKind::drumPad)
        {
            (void) controller.auditionDrumPad (nodeId, static_cast<int> (mapping->targetPortId),
                                               normalizedValue, normalizedValue > 0.0f);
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
                pendingParamChanges[{ nodeId, paramId }] = *value;
        }
        else
        {
            controller.updateMidiMappingSourceValue (mappingId, normalizedValue, nodeId, paramId);
        }
    });

    // Commit-worthy mapping changes resync live routes and persist.
    // Persisting is one undo step. Preview ticks skip this.
    midiMappingManager.setMappingsChangedCallback ([this]
    {
        const auto mappings = midiMappingManager.getMappings();
        controller.syncMidiModulationRoutes (mappings);
        controller.persistMidiMappings (mappings);
    });
}

void MidiBridge::start()
{
    // Restore the persisted input device. None leaves the hub closed.
    initialiseMidiDeviceFromSettings();

    // Hot-plug: unplug closes, replug reopens the same device.
    // The frontend list is pushed too.
    midiControllerHub.startWatchingForHotPlug();
    midiControllerHub.setDeviceStateChangedCallback ([this]
    {
        pushMidiDeviceUpdateEvent();
        // This watcher is the only OS device-list subscription.
        // So Piano Input devices reconcile here. setDevice is idempotent.
        controller.refreshPianoInputDevices();
        // MIDI Output nodes too: the OS list change covers outputs as well.
        controller.refreshMidiOutputDevices();
    });
}

void MidiBridge::tick (BridgeTick& tick)
{
    // Also expires a stale learn when nothing arrives.
    drainAndProcessMidiControllerMessages();
    tick.mark ("midiControllerDrain");

    for (const auto& [target, value] : pendingParamChanges)
        ctx.pushParamChanged (target.first, target.second, value);
    pendingParamChanges.clear();

    pushMidiControllerUpdateEvent();
    tick.mark ("midiControllerUpdate");

    pushMidiLearnStateEvent();
    tick.mark ("midiLearnState");
}

void MidiBridge::projectChanged (ProjectChange)
{
    pendingParamChanges.clear();
    resyncMidiMappingsFromProjectState();
}

void MidiBridge::registerFunctions (NativeFunctionRegistrar& r)
{
    r.add ("getMidiDeviceOptions", this, &MidiBridge::handleGetMidiDeviceOptions);
    r.add ("setMidiInputDevice", this, &MidiBridge::handleSetMidiInputDevice);
    // Per-node device, independent of the global hub.
    r.add ("setPianoInputDevice", this, &MidiBridge::handleSetPianoInputDevice);
    r.add ("setMidiOutputDevice", this, &MidiBridge::handleSetMidiOutputDevice);
    r.add ("startMidiLearn", this, &MidiBridge::handleStartMidiLearn);
    // beginLearn for switch inputs.
    r.add ("startMidiLearnForSwitchInput", this, &MidiBridge::handleStartMidiLearnForSwitchInput);
    // beginLearn for button macros.
    r.add ("startMidiLearnForButtonMacro", this, &MidiBridge::handleStartMidiLearnForButtonMacro);
    // beginLearn for drum pads.
    r.add ("startMidiLearnForDrumPad", this, &MidiBridge::handleStartMidiLearnForDrumPad);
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

    // For MIDI Output node dropdowns only.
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
    // Lets the UI show "reconnecting" instead of "None".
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

    // Async: the device opens in the background.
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
        // Explicit "None" is not an error.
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
        return;   // Nothing selected: keep the hub closed, no guessing.

    // Load path, so don't re-persist.
    const auto result = applyMidiInputDevice (identifier, false);
    if (! result.ok)
        juce::Logger::writeToLog ("MainComponent: could not restore saved MIDI input device \"" + identifier
                                  + "\" - leaving MIDI input closed.");
}

void MidiBridge::drainAndProcessMidiControllerMessages()
{
    // A non-empty drain arms the activity LED hold.
    const auto deviceIdentifier = midiControllerHub.getOpenDeviceIdentifier();
    const auto messages = midiControllerHub.drainPendingMessages();
    if (! messages.empty())
        midiActivityHoldTicks = midiActivityHoldTicksMax;

    // Never log per message here.
    // Continuous CC made logging the dominant tick cost.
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

// See MidiMappingManager::beginLearnForSwitchInput.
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

juce::var MidiBridge::handleStartMidiLearnForDrumPad (const juce::Array<juce::var>& args)
{
    if (! hasArgs (args, 2))
        return juce::var (false);

    const auto nodeId = static_cast<NodeId> (static_cast<int64_t> (args[0]));
    midiMappingManager.beginLearnForDrumPad (nodeId, static_cast<int> (args[1]));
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
        // Mappings are keyed by id: one param can have several.
        obj->setProperty ("id", static_cast<int64_t> (mapping.id));
        obj->setProperty ("deviceIdentifier", mapping.deviceIdentifier);
        obj->setProperty ("channel", mapping.channel);
        obj->setProperty ("messageType", midiMappingMessageTypeToString (mapping.messageType));
        obj->setProperty ("number", mapping.number);
        obj->setProperty ("targetNodeId", static_cast<int64_t> (mapping.targetNodeId));
        obj->setProperty ("targetParamId", static_cast<int> (mapping.targetParamId));
        // targetKind says which of param or port is live.
        obj->setProperty ("targetKind", midiMappingTargetKindToString (mapping.targetKind));
        obj->setProperty ("targetPortId", static_cast<int> (mapping.targetPortId));
        obj->setProperty ("amount", static_cast<double> (mapping.amount));
        obj->setProperty ("unipolar", mapping.unipolar);
        // relativeAccumulated is runtime-only, deliberately not exposed.
        obj->setProperty ("takeoverMode", midiTakeoverModeToString (mapping.takeoverMode));
        obj->setProperty ("relative", mapping.relative);
        // Written by setMidiMappingMomentary.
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
        // Tells a switch learn from a param learn.
        obj->setProperty ("targetKind", midiMappingTargetKindToString (midiMappingManager.getLearnTargetKind()));
        obj->setProperty ("targetPortId", static_cast<int> (midiMappingManager.getLearnTargetPortId()));

        // Re-learn only: highlights the row being rebound.
        if (const auto relearnId = midiMappingManager.getRelearnMappingId(); relearnId != invalidMidiMappingId)
            obj->setProperty ("relearnMappingId", static_cast<int64_t> (relearnId));
    }

    // Set after a session ends. Cleared by the next one.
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
