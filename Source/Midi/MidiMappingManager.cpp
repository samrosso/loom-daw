#include "MidiMappingManager.h"

namespace loom
{

namespace
{
    // Two's complement relative CC: 1-63 up, 65-127 down.
    // Binary offset and sign magnitude are not supported.
    int decodeRelativeDelta (int rawControllerValue)
    {
        return rawControllerValue < 64 ? rawControllerValue : rawControllerValue - 128;
    }

    // Momentary mappings claim both note on and off.
    bool claimsSource (const MidiMapping& candidate, int channel, MidiMappingMessageType type, int number)
    {
        if (candidate.channel != channel || candidate.number != number)
            return false;

        if (candidate.messageType == type)
            return true;

        return candidate.momentary
            && ((candidate.messageType == MidiMappingMessageType::noteOn && type == MidiMappingMessageType::noteOff)
                || (candidate.messageType == MidiMappingMessageType::noteOff && type == MidiMappingMessageType::noteOn));
    }

    // `excludeId` stops a re-learn colliding with itself.
    MidiMappingId findConflict (const std::vector<MidiMapping>& mappings, const juce::String& deviceIdentifier,
                                 int channel, MidiMappingMessageType type, int number, MidiMappingId excludeId)
    {
        for (const auto& candidate : mappings)
            if (candidate.id != excludeId && candidate.deviceIdentifier == deviceIdentifier
                && claimsSource (candidate, channel, type, number))
                return candidate.id;

        return invalidMidiMappingId;
    }
}

void MidiMappingManager::beginLearn (NodeId targetNodeId, uint32_t targetParamId)
{
    learning = true;
    learnTargetNodeId = targetNodeId;
    learnTargetParamId = targetParamId;
    learnTargetKind = MidiMappingTargetKind::param;
    learnTargetPortId = 0;
    learnDeadlineMs = juce::Time::getMillisecondCounter() + learnTimeoutMs;
    relearnTargetMappingId = invalidMidiMappingId;
    lastCaptureConflictMappingId = invalidMidiMappingId;
}

void MidiMappingManager::beginLearnForSwitchInput (NodeId targetNodeId, PortId targetPortId)
{
    learning = true;
    learnTargetNodeId = targetNodeId;
    learnTargetParamId = 0;
    learnTargetKind = MidiMappingTargetKind::switchInput;
    learnTargetPortId = targetPortId;
    learnDeadlineMs = juce::Time::getMillisecondCounter() + learnTimeoutMs;
    relearnTargetMappingId = invalidMidiMappingId;
    lastCaptureConflictMappingId = invalidMidiMappingId;
}

void MidiMappingManager::beginLearnForButtonMacro (NodeId targetNodeId, PortId targetPortId)
{
    learning = true;
    learnTargetNodeId = targetNodeId;
    learnTargetParamId = 0;
    learnTargetKind = MidiMappingTargetKind::buttonMacro;
    learnTargetPortId = targetPortId;
    learnDeadlineMs = juce::Time::getMillisecondCounter() + learnTimeoutMs;
    relearnTargetMappingId = invalidMidiMappingId;
    lastCaptureConflictMappingId = invalidMidiMappingId;
}

void MidiMappingManager::beginLearnForDrumPad (NodeId targetNodeId, int pad)
{
    learning = true;
    learnTargetNodeId = targetNodeId;
    learnTargetParamId = 0;
    learnTargetKind = MidiMappingTargetKind::drumPad;
    learnTargetPortId = static_cast<PortId> (pad);
    learnDeadlineMs = juce::Time::getMillisecondCounter() + learnTimeoutMs;
    relearnTargetMappingId = invalidMidiMappingId;
    lastCaptureConflictMappingId = invalidMidiMappingId;
}

void MidiMappingManager::beginRelearn (MidiMappingId mappingId)
{
    for (const auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        learning = true;
        learnTargetNodeId = mapping.targetNodeId;
        learnTargetParamId = mapping.targetParamId;
        learnTargetKind = mapping.targetKind;
        learnTargetPortId = mapping.targetPortId;
        learnDeadlineMs = juce::Time::getMillisecondCounter() + learnTimeoutMs;
        relearnTargetMappingId = mappingId;
        lastCaptureConflictMappingId = invalidMidiMappingId;
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::beginRelearn: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::cancelLearn()
{
    learning = false;
    learnTargetNodeId = invalidNodeId;
    learnTargetParamId = 0;
    learnTargetKind = MidiMappingTargetKind::param;
    learnTargetPortId = 0;
    relearnTargetMappingId = invalidMidiMappingId;
}

void MidiMappingManager::handleMessage (const juce::MidiMessage& message, const juce::String& deviceIdentifier)
{
    MidiMappingMessageType type;
    int number = 0;
    float normalizedValue = 0.0f;

    // Check isNoteOn first.
    // Velocity 0 note on then counts as note off.
    if (message.isController())
    {
        type = MidiMappingMessageType::controllerChange;
        number = message.getControllerNumber();
        normalizedValue = static_cast<float> (message.getControllerValue()) / 127.0f;
    }
    else if (message.isPitchWheel())
    {
        type = MidiMappingMessageType::pitchBend;
        number = 0;
        normalizedValue = static_cast<float> (message.getPitchWheelValue()) / 16383.0f;
    }
    else if (message.isNoteOn())
    {
        type = MidiMappingMessageType::noteOn;
        number = message.getNoteNumber();
        normalizedValue = message.getFloatVelocity();
    }
    else if (message.isNoteOff())
    {
        type = MidiMappingMessageType::noteOff;
        number = message.getNoteNumber();
        normalizedValue = message.getFloatVelocity();
    }
    else
    {
        // Ignore other types and keep listening.
        return;
    }

    const int channel = message.getChannel();

    // Routes even while learning.
    // Not const, because relativeAccumulated updates here.
    if (mappingTriggered)
        for (auto& mapping : mappings)
        {
            // Momentary mappings also need the other note half.
            const bool exactTypeMatch = mapping.messageType == type;
            const bool momentaryComplementMatch = mapping.momentary
                && ((mapping.messageType == MidiMappingMessageType::noteOn && type == MidiMappingMessageType::noteOff)
                    || (mapping.messageType == MidiMappingMessageType::noteOff && type == MidiMappingMessageType::noteOn));

            if (mapping.deviceIdentifier == deviceIdentifier && mapping.channel == channel && mapping.number == number
                && (exactTypeMatch || momentaryComplementMatch))
            {
                float valueToRoute = normalizedValue;

                if (mapping.momentary
                    && (type == MidiMappingMessageType::noteOn || type == MidiMappingMessageType::noteOff))
                {
                    const float pressed = mapping.targetKind == MidiMappingTargetKind::drumPad ? normalizedValue : 1.0f;
                    valueToRoute = type == MidiMappingMessageType::noteOn ? pressed : 0.0f;
                }
                else if (mapping.relative && type == MidiMappingMessageType::controllerChange)
                {
                    const int delta = decodeRelativeDelta (message.getControllerValue());
                    mapping.relativeAccumulated = juce::jlimit (0.0f, 1.0f,
                        mapping.relativeAccumulated + static_cast<float> (delta) / 127.0f);
                    valueToRoute = mapping.relativeAccumulated;
                }

                mappingTriggered (mapping.id, mapping.targetNodeId, mapping.targetParamId, valueToRoute);
            }
        }

    if (! learning)
        return;

    // cancelLearn keeps lastCaptureConflictMappingId for callers to read.
    if (const auto conflictId = findConflict (mappings, deviceIdentifier, channel, type, number, relearnTargetMappingId);
        conflictId != invalidMidiMappingId)
    {
        lastCaptureConflictMappingId = conflictId;
        juce::Logger::writeToLog ("MidiMappingManager: capture blocked - source already claimed by mapping "
                                  + juce::String (conflictId));
        cancelLearn();
        return;
    }

    // Re-learn replaces only the source fields.
    if (relearnTargetMappingId != invalidMidiMappingId)
    {
        for (auto& mapping : mappings)
        {
            if (mapping.id != relearnTargetMappingId)
                continue;

            mapping.deviceIdentifier = deviceIdentifier;
            mapping.channel = channel;
            mapping.messageType = type;
            mapping.number = number;
            mapping.relativeAccumulated = 0.5f;

            juce::Logger::writeToLog ("MidiMappingManager: re-learned mapping " + juce::String (mapping.id)
                                      + " <- " + message.getDescription());
            break;
        }
    }
    else
    {
        MidiMapping mapping;
        mapping.id = nextMappingId++;
        mapping.deviceIdentifier = deviceIdentifier;
        mapping.channel = channel;
        mapping.messageType = type;
        mapping.number = number;
        mapping.targetNodeId = learnTargetNodeId;
        mapping.targetParamId = learnTargetParamId;
        mapping.targetKind = learnTargetKind;
        mapping.targetPortId = learnTargetPortId;

        // Forced, since the UI offers no toggle here.
        if (mapping.targetKind == MidiMappingTargetKind::buttonMacro
            || mapping.targetKind == MidiMappingTargetKind::drumPad)
            mapping.momentary = true;

        mappings.push_back (mapping);

        juce::Logger::writeToLog ("MidiMappingManager: learned mapping " + juce::String (mapping.id) + " - node "
                                  + juce::String (mapping.targetNodeId) + " param " + juce::String (mapping.targetParamId)
                                  + " <- " + message.getDescription());
    }

    cancelLearn();

    if (mappingsChanged)
        mappingsChanged();
}

void MidiMappingManager::checkLearnTimeout()
{
    if (! learning)
        return;

    if (juce::Time::getMillisecondCounter() >= learnDeadlineMs)
    {
        juce::Logger::writeToLog ("MidiMappingManager: learn timed out with no matching message");
        cancelLearn();
    }
}

void MidiMappingManager::setMappingAmount (MidiMappingId mappingId, float amount)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.amount = juce::jlimit (-1.0f, 1.0f, amount);
        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::setMappingAmount: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::setMappingUnipolar (MidiMappingId mappingId, bool unipolar)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.unipolar = unipolar;
        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::setMappingUnipolar: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::setMappingTakeoverMode (MidiMappingId mappingId, MidiTakeoverMode mode)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.takeoverMode = mode;
        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::setMappingTakeoverMode: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::setMappingRelative (MidiMappingId mappingId, bool relative)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.relative = relative;
        mapping.relativeAccumulated = 0.5f;
        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::setMappingRelative: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::setMappingMomentary (MidiMappingId mappingId, bool momentary)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.momentary = momentary;
        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::setMappingMomentary: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::previewMappingAmount (MidiMappingId mappingId, float amount)
{
    for (auto& mapping : mappings)
    {
        if (mapping.id != mappingId)
            continue;

        mapping.amount = juce::jlimit (-1.0f, 1.0f, amount);
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::previewMappingAmount: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::removeMapping (MidiMappingId mappingId)
{
    for (size_t i = 0; i < mappings.size(); ++i)
    {
        if (mappings[i].id != mappingId)
            continue;

        mappings.erase (mappings.begin() + static_cast<std::ptrdiff_t> (i));

        if (relearnTargetMappingId == mappingId)
            cancelLearn();

        if (mappingsChanged)
            mappingsChanged();
        return;
    }

    juce::Logger::writeToLog ("MidiMappingManager::removeMapping: unknown mapping " + juce::String (mappingId));
}

void MidiMappingManager::restoreMappings (std::vector<MidiMapping> restoredMappings)
{
    cancelLearn();
    mappings = std::move (restoredMappings);

    nextMappingId = 1;
    for (const auto& mapping : mappings)
        nextMappingId = juce::jmax (nextMappingId, mapping.id + 1);
}

} // namespace loom
