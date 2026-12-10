#include "MidiSwitchProcessor.h"
#include "BlockPpq.h"

#include <algorithm>
#include <cmath>

namespace loom
{

MidiSwitchInputProcessor::MidiSwitchInputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int inputSlotIndex,
                                                     bool isTriggerCapture)
    : NodeProcessorBase (BusesProperties()),   // pure MIDI capture
      state (std::move (sharedState)),
      slotIndex (inputSlotIndex),
      triggerCapture (isTriggerCapture)
{
}

void MidiSwitchInputProcessor::prepareToPlay (double, int) {}
void MidiSwitchInputProcessor::releaseResources() {}

void MidiSwitchInputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    if (! triggerCapture && (slotIndex < 0 || slotIndex >= MidiSwitchState::maxInputs))
        return;

    auto& exchange = triggerCapture ? state->triggerSlot : state->inputSlots[(size_t) slotIndex];
    auto& slot = exchange.beginPublish();
    slot.numSamples = buffer.getNumSamples();

    // Raw messages up to three bytes.
    for (const auto metadata : midi)
        slot.push (metadata.samplePosition, metadata.data, metadata.numBytes);

    exchange.commitPublish();

    // The ordering connection carries nothing.
    midi.clear();
}

MidiSwitchOutputProcessor::MidiSwitchOutputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int maxInputCount)
    : NodeProcessorBase (BusesProperties()),   // no audio buses
      state (std::move (sharedState)),
      maxInputs (maxInputCount)
{
    random.setSeedRandomly();
}

void MidiSwitchOutputProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate;
    scheduleResetPending = true;
    sounding.reset();
    switchPointCount = 0;
    currentActiveInput = 0;
    triggerStepIndex = 0;
    triggerArmedStepIndex = -1;
    sequenceLive = false;
    sequenceLiveFlag.store (false, std::memory_order_relaxed);
    wasPlayingLastBlock = false;
    activeInput.store (0, std::memory_order_relaxed);
    pendingInput.store (0, std::memory_order_relaxed);
    pendingForceRelease.store (false, std::memory_order_relaxed);
    laneFollower.reset();
    jumpDetector.reset();
    lastNonOffInput = 0;
}

void MidiSwitchOutputProcessor::releaseResources() {}

void MidiSwitchOutputProcessor::setParamValue (uint32_t paramId, float value)
{
    // Atomics only: automation calls this on audio.
    if (paramId == modeParamId)
        state->paramMode.store (static_cast<MidiSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (value)))),
                                std::memory_order_relaxed);
    else if (paramId == gridDivisionParamId)
        state->paramGridBeats.store (juce::jmax (0.0625, static_cast<double> (value)), std::memory_order_relaxed);
}

void MidiSwitchOutputProcessor::setSwitchState (MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                                                const std::vector<MidiSwitchRotationStep>& rotation,
                                                const std::vector<MidiSwitchInputWeight>& weights,
                                                const std::vector<PortId>& inputPorts)
{
    MidiSwitchScheduleSnapshot snapshot;
    snapshot.mode = mode;

    // The grid is a fraction of a beat.
    const double beats = gridDenominator > 0 ? static_cast<double> (gridNumerator) / static_cast<double> (gridDenominator)
                                              : 4.0;
    snapshot.gridLengthBeats = juce::jmax (0.0625, beats);

    snapshot.rotationCount = juce::jmin (static_cast<int> (rotation.size()), MidiSwitchScheduleSnapshot::maxRotationSteps);
    for (int i = 0; i < snapshot.rotationCount; ++i)
        snapshot.rotation[(size_t) i] = { rotation[(size_t) i].inputPort,
                                          snapSequenceStepBeats (rotation[(size_t) i].lengthBeats) };

    snapshot.weightCount = juce::jmin (static_cast<int> (weights.size()), MidiSwitchScheduleSnapshot::maxInputs);
    for (int i = 0; i < snapshot.weightCount; ++i)
        snapshot.weights[(size_t) i] = { weights[(size_t) i].inputPort, juce::jmax (0.0f, weights[(size_t) i].weight) };

    snapshot.inputPortCount = juce::jmin (static_cast<int> (inputPorts.size()), MidiSwitchScheduleSnapshot::maxInputs);
    for (int i = 0; i < snapshot.inputPortCount; ++i)
        snapshot.inputPorts[(size_t) i] = inputPorts[(size_t) i];

    state->publishSchedule (snapshot);
}

void MidiSwitchOutputProcessor::queueInput (PortId inputPort) noexcept
{
    state->manualQueue.store (inputPort, std::memory_order_release);
}

void MidiSwitchOutputProcessor::notifyInputDisconnected (PortId inputPort) noexcept
{
    if (inputPort == activeInput.load (std::memory_order_relaxed))
        pendingForceRelease.store (true, std::memory_order_release);
}

PortId MidiSwitchOutputProcessor::resolveNextInput (const MidiSwitchScheduleSnapshot& schedule) noexcept
{
    if (schedule.inputPortCount <= 0)
        return 0;

    // Manual queue wins in any mode, consumed once.
    const auto queued = state->manualQueue.exchange (0, std::memory_order_acq_rel);
    if (queued == switchStopPortId)
    {
        // Stop pick: the caller sees stoppedByUser and goes silent.
        stoppedByUser = true;
        return 0;
    }

    // Resume only means something in Sequence mode: dropped here.
    if (queued != 0 && queued != switchResumeSequencePortId)
    {
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == queued)
            {
                stoppedByUser = false;
                return queued;
            }
        // Queued input no longer exists: keep current.
        // Falling through would advance Rotation early.
        return currentActiveInput != 0 ? currentActiveInput
                                       : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
    }

    if (schedule.mode == MidiSwitchMode::Random)
    {
        // No weights yet must still randomize uniformly.
        if (schedule.weightCount <= 0)
            return schedule.inputPortCount > 0 ? schedule.inputPorts[(size_t) random.nextInt (schedule.inputPortCount)] : 0;

        // Missing weight means 0: never picked.
        float totalWeight = 0.0f;
        for (int i = 0; i < schedule.weightCount; ++i)
            totalWeight += schedule.weights[(size_t) i].weight;

        if (totalWeight <= 0.0f)
            return currentActiveInput != 0 ? currentActiveInput : schedule.inputPorts[0];

        const float pick = random.nextFloat() * totalWeight;
        float running = 0.0f;
        for (int i = 0; i < schedule.weightCount; ++i)
        {
            running += schedule.weights[(size_t) i].weight;
            if (pick < running)
                return schedule.weights[(size_t) i].inputPort;
        }

        return schedule.weights[(size_t) (schedule.weightCount - 1)].inputPort;
    }

    // Manual: keep active, else the first input.
    return currentActiveInput != 0 ? currentActiveInput : schedule.inputPorts[0];
}

PortId MidiSwitchOutputProcessor::sequenceInputAt (const MidiSwitchScheduleSnapshot& schedule, double ppq,
                                                   double* stepEndBeat) const noexcept
{
    // An empty list walks every input.
    const bool authored = schedule.rotationCount > 0;
    const auto cursor = switchSequenceAt (
        authored ? schedule.rotationCount : schedule.inputPortCount,
        [&] (int i) -> std::pair<PortId, double>
        {
            if (authored)
                return { schedule.rotation[(size_t) i].inputPort, schedule.rotation[(size_t) i].lengthBeats };
            return { schedule.inputPorts[(size_t) i], schedule.gridLengthBeats };
        },
        ppq);

    if (stepEndBeat != nullptr)
        *stepEndBeat = cursor.stepIndex >= 0 ? cursor.stepEndBeat : ppq + 1.0e9;
    return cursor.inputPort;
}

void MidiSwitchOutputProcessor::switchActiveInput (PortId nextActiveInput, int sampleOffset, juce::MidiBuffer&) noexcept
{
    if (nextActiveInput == currentActiveInput || nextActiveInput == 0)
        return;

    // The outgoing input releases at this sample.
    noteSwitchPoint (sampleOffset, nextActiveInput);

    currentActiveInput = nextActiveInput;
    lastNonOffInput = nextActiveInput;
    activeInput.store (currentActiveInput, std::memory_order_relaxed);
    changeReporter.noteSwitch (sampleOffset);
}

void MidiSwitchOutputProcessor::switchToOff (int sampleOffset, juce::MidiBuffer&) noexcept
{
    if (currentActiveInput == 0)
        return;

    noteSwitchPoint (sampleOffset, 0);

    lastNonOffInput = currentActiveInput;
    currentActiveInput = 0;
    activeInput.store (0, std::memory_order_relaxed);
    changeReporter.noteSwitch (sampleOffset);
}

void MidiSwitchOutputProcessor::noteSwitchPoint (int sampleOffset, PortId input) noexcept
{
    // Clamp so points stay in sample order.
    if (switchPointCount > 0)
        sampleOffset = juce::jmax (sampleOffset, switchPoints[(size_t) (switchPointCount - 1)].sampleOffset);

    if (switchPointCount < maxSwitchPointsPerBlock)
    {
        switchPoints[(size_t) switchPointCount++] = { sampleOffset, input };
    }
    else
    {
        // Out of room: update the last point.
        switchPoints[(size_t) (maxSwitchPointsPerBlock - 1)].input = input;
    }
}

void MidiSwitchOutputProcessor::releaseSounding (int sampleOffset, juce::MidiBuffer& midiOut) noexcept
{
    sounding.appendReleases (midiOut, sampleOffset);
    sounding.reset();
}

void MidiSwitchOutputProcessor::copyActiveInputEvents (int numSamples, juce::MidiBuffer& midiOut) noexcept
{
    // DESIGN NOTE: one segment per active input.
    // Each passes only its own events.
    // Otherwise mid-block switches mistimed and cut notes.
    PortId input = blockStartInput;
    int start = 0;

    for (int s = 0; s <= switchPointCount; ++s)
    {
        const int end = s < switchPointCount ? juce::jlimit (start, numSamples, switchPoints[(size_t) s].sampleOffset)
                                             : numSamples;

        if (input != 0 && input <= static_cast<PortId> (maxInputs) && end > start)
        {
            const auto& slot = state->inputSlots[(size_t) (input - 1)].read();
            for (int i = 0; i < slot.count; ++i)
            {
                const auto& e = slot.events[(size_t) i];
                const int offset = juce::jlimit (0, numSamples - 1, e.sampleOffset);
                if (offset < start || offset >= end)
                    continue;

                midiOut.addEvent (e.bytes.data(), (int) e.size, offset);
                sounding.observe (e.bytes.data(), (int) e.size);
            }
        }

        if (s < switchPointCount)
        {
            releaseSounding (end, midiOut);
            input = switchPoints[(size_t) s].input;
            start = end;
        }
    }

    switchPointCount = 0;
}

void MidiSwitchOutputProcessor::restartForAutoSegment (const MidiSwitchScheduleSnapshot& schedule, int sampleOffset,
                                                       double segmentStartPpq, juce::MidiBuffer& midiOut) noexcept
{
    // Same reset as Stop. The lane ends live too.
    triggerStepIndex = 0;
    triggerArmedStepIndex = -1;
    sequenceLive = false;

    const PortId firstDeclared = schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0;
    PortId target = 0;

    if (schedule.mode == MidiSwitchMode::Sequence)
    {
        target = sequenceInputAt (schedule, segmentStartPpq);
    }
    else if (schedule.mode == MidiSwitchMode::Trigger)
    {
        target = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort : firstDeclared;
    }
    else
    {
        // DESIGN NOTE: Manual and Random keep the current input.
        // Leaving Off restores the pre-Off input.
        target = currentActiveInput != 0 ? currentActiveInput
                                         : (lastNonOffInput != 0 ? lastNonOffInput : firstDeclared);
    }

    bool exists = false;
    for (int i = 0; i < schedule.inputPortCount; ++i)
        exists = exists || schedule.inputPorts[(size_t) i] == target;
    if (! exists)
        target = firstDeclared;

    switchActiveInput (target, sampleOffset, midiOut);
}

void MidiSwitchOutputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut)
{
    buffer.clear();
    midiOut.clear();

    // Flush notes of a disconnected input.
    // Runs even without a transport position.
    if (pendingForceRelease.exchange (false, std::memory_order_acq_rel))
        releaseSounding (0, midiOut);

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
        return;   // no host position: silent

    const auto ppqOpt = position->getPpqPosition();
    const auto bpmOpt = position->getBpm();
    if (! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
        return;

    const bool isPlayingNow = position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());
    changeReporter.beginBlock (currentActiveInput);   // automation record

    const bool published = state->schedules.acquireLatest();
    auto schedule = state->schedules.readBuffer();
    schedule.mode = state->paramMode.load (std::memory_order_relaxed);
    schedule.gridLengthBeats = state->paramGridBeats.load (std::memory_order_relaxed);
    const bool scheduleChanged = published || schedule.mode != appliedMode || schedule.gridLengthBeats != appliedGridBeats;
    appliedMode = schedule.mode;
    appliedGridBeats = schedule.gridLengthBeats;

    // Re-validate the active input after a schedule change.
    if (scheduleChanged || scheduleResetPending)
    {
        scheduleResetPending = false;

        // Any schedule change restarts Trigger at step 0.
        // 0 means "on step 0", not before it.
        triggerStepIndex = 0;
        triggerArmedStepIndex = -1;   // discard any arm from before the edit

        // Leaving or entering Sequence ends live.
        if (schedule.mode != lastSeenMode)
            sequenceLive = false;
        lastSeenMode = schedule.mode;

        bool stillExists = false;
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == currentActiveInput)
                stillExists = true;

        // Trigger restarts at step 0; others keep active.
        PortId desiredActive = currentActiveInput;
        if (! stillExists)
            desiredActive = schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0;
        if (schedule.mode == MidiSwitchMode::Trigger && schedule.rotationCount > 0)
            desiredActive = schedule.rotation[(size_t) 0].inputPort;

        // Lane Input and Off segments decide the input.
        if (laneFollower.isHoldingInputOrOff())
            desiredActive = (currentActiveInput == 0 || stillExists) ? currentActiveInput
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);

        // A stopped node stays stopped through any schedule edit.
        if (stoppedByUser)
            desiredActive = 0;

        if (desiredActive != currentActiveInput)
        {
            // Release outgoing state first, at sample 0.
            releaseSounding (0, midiOut);

            currentActiveInput = desiredActive;
        }

        activeInput.store (currentActiveInput, std::memory_order_relaxed);
    }

    const int numSamples = buffer.getNumSamples();

    if (! isPlayingNow || schedule.inputPortCount <= 0)
    {
        // Stop resets Trigger's step pointer.
        if (! isPlayingNow && wasPlayingLastBlock && schedule.mode == MidiSwitchMode::Trigger)
        {
            triggerStepIndex = 0;
            triggerArmedStepIndex = -1;   // discard any arm from before Stop

            const PortId firstStepInput = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
            if (firstStepInput != 0 && ! stoppedByUser)
                currentActiveInput = firstStepInput;
        }

        // Sequence follows seeks even while stopped.
        if (! isPlayingNow && schedule.mode == MidiSwitchMode::Sequence && ! sequenceLive && ! stoppedByUser)
        {
            const PortId stepInput = sequenceInputAt (schedule, *ppqOpt);
            if (stepInput != 0)
                currentActiveInput = stepInput;
        }

        wasPlayingLastBlock = isPlayingNow;
        sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);

        // Next Play enters its segment afresh.
        laneFollower.reset();

        // Stopped or unwired: release once, stay silent.
        releaseSounding (0, midiOut);

        activeInput.store (currentActiveInput, std::memory_order_relaxed);
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
        return;
    }

    wasPlayingLastBlock = true;

    // Later switches become switch points.
    blockStartInput = currentActiveInput;
    switchPointCount = 0;

    const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
    const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
    const double gridLengthBeats = schedule.gridLengthBeats;

    // Grid crossing offset, shared by every mode.
    //
    // Compare integer grid indices at both block ends.
    // End ppq comes from sample position, never start plus length.
    // So indices telescope and no boundary drops.
    // Under a tempo map: transport's ppqAtSample().
    const auto samplesOpt = position->getTimeInSamples();
    const auto mapped = tempoMapBlockPpq (playHead, *position, numSamples);
    const double blockStartPpq = mapped ? mapped->start
        : samplesOpt.hasValue()
        ? static_cast<double> (*samplesOpt) / currentSampleRate * (*bpmOpt) / 60.0
        : *ppqOpt;
    const double blockEndPpq = mapped ? mapped->end
        : samplesOpt.hasValue()
        ? static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * (*bpmOpt) / 60.0
        : *ppqOpt + blockBeats;

    // --- Arrangement lane, if any ---
    // Entered segments switch at their offsets.
    // Mode logic runs only in a trailing Auto segment.
    const bool laneChanged = state->arrangementLane.acquireLatest();
    const auto& lane = state->arrangementLane.latest();
    const bool wasFollowingLane = laneFollower.isFollowing();
    std::array<ArrangementLaneFollower::Entry, ArrangementLaneFollower::maxEntriesPerBlock> laneEntries;
    const int laneEntryCount = laneFollower.process (lane, laneChanged, blockStartPpq, blockEndPpq,
                                                     samplesPerBeat, numSamples, jumped, laneEntries);
    int autoStartOffset = 0;

    for (int e = 0; e < laneEntryCount; ++e)
    {
        const auto& entry = laneEntries[(size_t) e];
        if (entry.kind == LaneSegmentKind::Input)
        {
            bool exists = false;
            for (int i = 0; i < schedule.inputPortCount; ++i)
                exists = exists || schedule.inputPorts[(size_t) i] == entry.inputPort;
            if (exists)
            {
                stoppedByUser = false;   // the lane takes over from a Stop pick
                switchActiveInput (entry.inputPort, entry.sampleOffset, midiOut);
            }
        }
        else if (entry.kind == LaneSegmentKind::Off)
        {
            switchToOff (entry.sampleOffset, midiOut);
        }
        else
        {
            stoppedByUser = false;   // the lane takes over from a Stop pick
            restartForAutoSegment (schedule, entry.sampleOffset,
                                   blockStartPpq + static_cast<double> (entry.sampleOffset) / samplesPerBeat, midiOut);
            autoStartOffset = entry.sampleOffset;
        }
    }

    // DESIGN NOTE: releasing an Off lane restores
    // the pre-Off input, avoiding silence.
    if (wasFollowingLane && ! laneFollower.isFollowing() && currentActiveInput == 0 && schedule.inputPortCount > 0
        && ! stoppedByUser)
    {
        PortId restore = schedule.inputPorts[0];
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == lastNonOffInput)
                restore = lastNonOffInput;
        switchActiveInput (restore, 0, midiOut);
    }

    const bool modeLogicRuns = ! laneFollower.isHoldingInputOrOff();
    const double modeStartPpq = blockStartPpq + static_cast<double> (autoStartOffset) / samplesPerBeat;

    // Whole-bar grids count real bars, see BlockPpq.h.
    // A wrap onto a grid line still crosses it.
    const double crossFromPpq = jumped && autoStartOffset == 0 ? modeStartPpq - 1.0 / samplesPerBeat : modeStartPpq;
    const auto crossing = findGridCrossing (playHead, crossFromPpq, blockEndPpq, gridLengthBeats);
    const bool crossed = modeLogicRuns && crossing.crossed;
    int crossingSampleOffset = 0;

    if (crossed)
    {
        const double nextBoundaryBeat = crossing.boundaryBeat;
        const double beatsToBoundary = nextBoundaryBeat - blockStartPpq;
        crossingSampleOffset = juce::jlimit (0, numSamples - 1,
                                             static_cast<int> (std::lround (beatsToBoundary * samplesPerBeat)));
    }

    if (! modeLogicRuns)
    {
        // Lane holds: ignore Trigger In, keep manual queue.
        state->triggerSlot.read();
        state->triggerSlot.consume();
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else if (schedule.mode == MidiSwitchMode::Trigger)
    {
        // Manual override lands at the Auto segment's start.
        const auto queuedManual = state->manualQueue.exchange (0, std::memory_order_acq_rel);
        if (queuedManual == switchStopPortId)
        {
            // Stop pick lands immediately here too.
            stoppedByUser = true;
            triggerArmedStepIndex = -1;
            switchToOff (autoStartOffset, midiOut);
        }
        else if (queuedManual != 0)
        {
            bool exists = false;
            for (int i = 0; i < schedule.inputPortCount; ++i)
                if (schedule.inputPorts[(size_t) i] == queuedManual)
                    exists = true;

            if (exists)
            {
                stoppedByUser = false;
                switchActiveInput (queuedManual, autoStartOffset, midiOut);
            }
        }

        // Note On ARMS the next step until the grid.
        // Several before a boundary compound.
        const auto& triggerSlotData = state->triggerSlot.read();
        for (int i = 0; i < triggerSlotData.count; ++i)
        {
            const auto& e = triggerSlotData.events[(size_t) i];
            if (! e.isNoteOn() || schedule.rotationCount <= 0 || stoppedByUser)
                continue;   // stopped: Trigger In waits for a pick

            const int fromIndex = triggerArmedStepIndex >= 0 ? triggerArmedStepIndex : triggerStepIndex;
            triggerArmedStepIndex = (fromIndex + 1) % schedule.rotationCount;
        }

        // Consume so note-ons can't replay.
        state->triggerSlot.consume();

        if (crossed && triggerArmedStepIndex >= 0)
        {
            triggerStepIndex = triggerArmedStepIndex;
            triggerArmedStepIndex = -1;
            switchActiveInput (schedule.rotation[(size_t) triggerStepIndex].inputPort, crossingSampleOffset, midiOut);
        }

        // Show the armed step like a manual queue.
        pendingInput.store (triggerArmedStepIndex >= 0
                                 ? schedule.rotation[(size_t) triggerArmedStepIndex].inputPort
                                 : state->manualQueue.load (std::memory_order_relaxed),
                             std::memory_order_relaxed);
    }
    else if (schedule.mode == MidiSwitchMode::Sequence)
    {
        // Sequence: step comes from song position.
        // A queued pick lands on the Quantize boundary.
        auto offsetOf = [&] (double beat)
        {
            return juce::jlimit (0, numSamples - 1, static_cast<int> (std::lround ((beat - blockStartPpq) * samplesPerBeat)));
        };
        auto inputExists = [&schedule] (PortId port)
        {
            for (int i = 0; i < schedule.inputPortCount; ++i)
                if (schedule.inputPorts[(size_t) i] == port)
                    return true;
            return false;
        };

        bool following = ! sequenceLive && ! stoppedByUser;
        double stepEnd = 0.0;
        const PortId startInput = sequenceInputAt (schedule, modeStartPpq, &stepEnd);

        if (following && startInput != 0)
            switchActiveInput (startInput, autoStartOffset, midiOut);

        const bool queueLands = crossed && state->manualQueue.load (std::memory_order_relaxed) != 0;
        bool queueDone = ! queueLands;
        const double queueBeat = queueLands ? crossing.boundaryAt (0) : 0.0;

        for (int guard = 0; guard < 64; ++guard)
        {
            const bool stepInBlock = startInput != 0 && stepEnd <= blockEndPpq;   // `(start, end]`

            if (! queueDone && (! stepInBlock || queueBeat <= stepEnd))
            {
                queueDone = true;
                const auto queued = state->manualQueue.exchange (0, std::memory_order_acq_rel);
                if (queued == switchResumeSequencePortId)
                {
                    sequenceLive = false;
                    stoppedByUser = false;
                    following = true;
                    switchActiveInput (sequenceInputAt (schedule, queueBeat), offsetOf (queueBeat), midiOut);
                }
                else if (queued == switchStopPortId)
                {
                    sequenceLive = true;
                    stoppedByUser = true;
                    following = false;
                    switchToOff (offsetOf (queueBeat), midiOut);
                }
                else if (queued != 0 && inputExists (queued))
                {
                    sequenceLive = true;
                    stoppedByUser = false;
                    following = false;
                    switchActiveInput (queued, offsetOf (queueBeat), midiOut);
                }
                continue;
            }

            if (! stepInBlock)
                break;

            const double boundary = stepEnd;
            const PortId stepInput = sequenceInputAt (schedule, boundary, &stepEnd);
            if (! (stepEnd > boundary))
                break;   // degenerate list, never loop in place
            if (following)
                switchActiveInput (stepInput, offsetOf (boundary), midiOut);
        }

        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else
    {
        PortId nextActiveInput = currentActiveInput;

        if (crossed)
        {
            // Resolve once per crossed boundary, not per block.
            const int boundariesCrossed = crossing.count;

            for (int b = 0; b < boundariesCrossed; ++b)
            {
                const auto queuedPeek = state->manualQueue.load (std::memory_order_relaxed);

                // Stopped: only a new pick resolves.
                if (stoppedByUser && queuedPeek == 0)
                    continue;

                if (queuedPeek != 0 || schedule.mode == MidiSwitchMode::Random)
                    nextActiveInput = resolveNextInput (schedule);
            }
        }

        // Mirror what's still queued, so pending stays visible.
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);

        if (stoppedByUser)
            switchToOff (crossingSampleOffset, midiOut);
        else
            switchActiveInput (nextActiveInput, crossingSampleOffset, midiOut);
    }

    sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);

    // Input processors run earlier in the same pass.
    copyActiveInputEvents (numSamples, midiOut);

    // Automation record: report this block's landing, if any.
    changeReporter.endBlock (currentActiveInput, blockStartPpq, samplesPerBeat);
}

} // namespace loom
