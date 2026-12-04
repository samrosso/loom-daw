#include "MidiMappingManager.h"

namespace loom
{

namespace
{
    // M-MIDI.9: "Relative1"/two's-complement relative-encoder CC decoding,
    // the most common convention in the wild (Mackie Control / Native
    // Instruments style): 1-63 is a positive (clockwise) step of that
    // magnitude, 65-127 is a negative (counter-clockwise) step of
    // (raw - 128), 0/64 fall out of the same formula as harmless
    // zero/near-zero deltas. The only relative encoding this milestone
    // decodes; binary-offset (Doepfer, 64-centered) and sign-magnitude
    // (Behringer/Akai) controllers exist too but need their own decode
    // function. A documented gap, not silently unsupported.
    int decodeRelativeDelta (int rawControllerValue)
    {
        return rawControllerValue < 64 ? rawControllerValue : rawControllerValue - 128;
    }

    // M-MIDI.11: does `candidate` already claim (channel, type, number)? True
    // for an exact messageType match, OR when `candidate` is momentary and
    // `type` is the type COMPLEMENTARY to its captured one, the same rule
    // handleMessage's routing loop applies when deciding whether a momentary
    // mapping should respond to a given message. Kept as one shared
    // definition of "the same control" rather than two that could drift
    // apart.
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

    // M-MIDI.11: the id of an existing mapping (other than `excludeId`) that
    // already claims (deviceIdentifier, channel, type, number), or
    // invalidMidiMappingId if none does. `excludeId` lets a re-learn check
    // against every OTHER mapping without colliding with itself.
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

    // Order matters: juce::MidiMessage::isNoteOn() excludes velocity-0
    // note-on by default (the correct read for "is this a genuine note-on")
    // and isNoteOff() includes it by default (the correct read for "is this
    // a genuine note-off, including the velocity-0-note-on convention some
    // hardware uses instead of a real 0x8n status byte"), so checking
    // isNoteOn first keeps those two defaults from fighting on a velocity-0
    // message. getFloatVelocity() is valid for both note-on and note-off
    // (see juce_MidiMessage.h), used as-is for noteOff too rather than
    // hardcoding 0, so a controller that reports a genuine release velocity
    // is honoured.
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
        // Not a type this milestone learns from or routes (aftertouch,
        // clock, sysex, ...); keep listening for a relevant message instead
        // of consuming the learn session on it.
        return;
    }

    const int channel = message.getChannel();

    // Routing (M-MIDI.4/M-MIDI.5/M-MIDI.9/M-MIDI.10): fires for every
    // mapping that existed before this call, regardless of learn state (see
    // handleMessage's doc comment). A relative-flagged CC mapping (M-MIDI.9)
    // replaces the plain absolute `normalizedValue` above with its
    // accumulated position (decoded from this message's raw controller value
    // as a signed delta, nudged into relativeAccumulated, clamped) before
    // handing it to the callback; a momentary-flagged note mapping
    // (M-MIDI.10) instead forces the routed value to exactly 1.0/0.0 for a
    // press/release, ignoring the message's velocity-derived fraction. Every
    // other case is unaffected. The loop is mutable (not `const auto&`) only
    // for relativeAccumulated, the one piece of per-mapping state this class
    // owns and updates.
    if (mappingTriggered)
        for (auto& mapping : mappings)
        {
            // M-MIDI.10: a momentary mapping also matches the COMPLEMENTARY
            // note type (a mapping captured from a note-on additionally
            // matches its own note-off, and vice versa); the exact-type
            // match alone would never see the release half of a press/
            // release pair, since messageType only holds whichever one MIDI
            // Learn captured.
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
                    valueToRoute = type == MidiMappingMessageType::noteOn ? 1.0f : 0.0f;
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

    // M-MIDI.11: blocked instead of completed if this exact source is
    // already claimed by another mapping. relearnTargetMappingId is
    // invalidMidiMappingId for a fresh capture (excludes nothing) and the
    // mapping's own id for a re-learn (excludes itself, so relearning onto
    // its own current source never self-blocks). No mapping is
    // appended/rebound either way; learning still ends via cancelLearn()
    // below, but lastCaptureConflictMappingId is left set afterward
    // (cancelLearn never touches it) so a caller can tell a block apart from
    // a capture.
    if (const auto conflictId = findConflict (mappings, deviceIdentifier, channel, type, number, relearnTargetMappingId);
        conflictId != invalidMidiMappingId)
    {
        lastCaptureConflictMappingId = conflictId;
        juce::Logger::writeToLog ("MidiMappingManager: capture blocked - source already claimed by mapping "
                                  + juce::String (conflictId));
        cancelLearn();
        return;
    }

    // M-MIDI.7: a re-learn overwrites the existing mapping's source fields
    // in place (id/target/amount/unipolar all untouched) rather than
    // appending a new one. relearnTargetMappingId is only set by
    // beginRelearn, itself only reachable after confirming the mapping still
    // exists, so this loop is expected to always find it; if the mapping
    // vanished from under us (impossible in practice given the
    // message-thread-only contract) this falls through to cancelLearn()
    // below with nothing rebound rather than creating a mapping the user
    // never asked to capture.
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

        // Button Macro addition: a button press has a genuine down/up shape
        // (not a single-fire click like switchInput), so this target kind is
        // always momentary, forced here rather than left for the user to
        // toggle, since MidiPanel.tsx never shows a "Mom" control for one
        // (see MidiMappingTargetKind's comment). This is what makes
        // handleMessage's routing loop above (and its COMPLEMENTARY-type
        // matching) see this mapping's own note-off half
        // too, not just the captured note-on.
        if (mapping.targetKind == MidiMappingTargetKind::buttonMacro)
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
