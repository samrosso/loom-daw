#include "MidiSwitchProcessor.h"
#include "BlockPpq.h"

#include <algorithm>
#include <cmath>

namespace loom
{

MidiSwitchInputProcessor::MidiSwitchInputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int inputSlotIndex,
                                                     bool isTriggerCapture)
    : AudioProcessor (BusesProperties()),   // no audio buses - pure MIDI capture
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

    // Every message of up to three bytes, raw: channel, CCs, bend,
    // aftertouch and pedals included (see MidiSwitchInputSlot::Event).
    for (const auto metadata : midi)
        slot.push (metadata.samplePosition, metadata.data, metadata.numBytes);

    exchange.commitPublish();

    // Nothing travels on the ordering connection into the output processor.
    midi.clear();
}

MidiSwitchOutputProcessor::MidiSwitchOutputProcessor (std::shared_ptr<MidiSwitchState> sharedState, int maxInputCount)
    : AudioProcessor (BusesProperties()),   // no audio buses - see this class's header comment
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
    // Mode/Grid division are read straight out of the published schedule
    // snapshot each block (see processBlock() below) rather than cached
    // here as their own atomics — GraphModel::setMidiSwitchState already
    // republishes the whole schedule (including mode/grid) on every edit,
    // and setParam()'s generic ParameterizedNode dispatch (GraphModel::
    // setParam) would otherwise be the only way Mode/Grid ever reach this
    // processor at all, since they're real ParamDescriptors (see the plan's
    // "Mode and Grid division are good fits for ordinary ParamDescriptors"
    // decision). A bare setParam() call with no matching setSwitchState()
    // call (e.g. undo/redo replaying just a param write) would otherwise
    // leave this processor's schedule stale - so this pushes a full
    // resolved snapshot too, preserving whatever rotation/weights/inputs
    // the last real setSwitchState() call published, changing only the one
    // field this call is about.
    auto snapshot = state->lastSchedule;

    if (paramId == modeParamId)
        snapshot.mode = static_cast<MidiSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (value))));
    else if (paramId == gridDivisionParamId)
        snapshot.gridLengthBeats = juce::jmax (0.0625, static_cast<double> (value));
    else
    {
        return;
    }

    state->publishSchedule (snapshot);
}

void MidiSwitchOutputProcessor::setSwitchState (MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                                                const std::vector<MidiSwitchRotationStep>& rotation,
                                                const std::vector<MidiSwitchInputWeight>& weights,
                                                const std::vector<PortId>& inputPorts)
{
    MidiSwitchScheduleSnapshot snapshot;
    snapshot.mode = mode;

    // gridNumerator/gridDenominator express the grid directly as a fraction
    // of a beat (e.g. 1/4 = a quarter-beat, 4/1 = 4 beats = one bar at
    // 4/4) — the same unit setParamValue's own gridDivisionParamId value
    // already uses, so the bridge/test-facing numerator+denominator path
    // and the LengthField-facing direct-beats path agree on what "the
    // grid" means regardless of which one last wrote it.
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

    // Manual queue always wins as a one-off override, in any mode - see
    // GraphTypes.h's MidiSwitchMode comment. Consumed (cleared) so it only
    // ever lands once.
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
        // A queued input that no longer exists (port removed after it was
        // queued) is dropped cleanly: falling through to the mode's own
        // resolution below would make Rotation advance to its NEXT step
        // (early, onto the wrong input) or Random re-pick, both wrong for a
        // queue that points at nothing. Keep whatever's already active.
        return currentActiveInput != 0 ? currentActiveInput
                                       : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
    }

    if (schedule.mode == MidiSwitchMode::Random)
    {
        // Nothing authored at all yet - Random was just switched on and
        // nobody has ever dragged a weight slider (MidiSwitchScheduleSnapshot::
        // weights only ever gets populated by an explicit slider drag - see
        // WeightsEditor's commitWeights in MidiSwitchNode.tsx). Falling
        // through to the "treat a missing entry as weight 0" logic below
        // would leave totalWeight at 0 for every input, so Random would
        // never actually randomize until the user happened to touch a
        // slider - fall back to a uniform pick across every currently-
        // declared input instead.
        if (schedule.weightCount <= 0)
            return schedule.inputPortCount > 0 ? schedule.inputPorts[(size_t) random.nextInt (schedule.inputPortCount)] : 0;

        // Weighted pick over whichever inputs currently have a declared
        // weight; an input with no weight entry is treated as weight 0 (not
        // included) rather than defaulting to 1 - GraphModel::
        // setMidiSwitchState always publishes a full weights list alongside
        // the current input set (see ProjectController's own mirror) once
        // ANY weight has been touched, so an omitted entry at that point
        // means the caller explicitly wants that input never picked, not
        // "forgot to set a weight."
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

    // Manual mode: nothing automated resolves a new input - keep whatever's
    // already active (or the first declared input if nothing's active yet).
    return currentActiveInput != 0 ? currentActiveInput : schedule.inputPorts[0];
}

PortId MidiSwitchOutputProcessor::sequenceInputAt (const MidiSwitchScheduleSnapshot& schedule, double ppq,
                                                   double* stepEndBeat) const noexcept
{
    // Reported bug, kept from the old Rotation mode: an empty authored list
    // used to freeze the node. It walks every declared input instead, one
    // Quantize length each, until a list is authored.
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

    // The outgoing input is released at this sample by
    // copyActiveInputEvents, after its own events up to here have passed.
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
    // Sample order is what the copy relies on. Every caller already moves
    // forward through the block; clamp anyway so a stray earlier offset
    // can never reorder segments.
    if (switchPointCount > 0)
        sampleOffset = juce::jmax (sampleOffset, switchPoints[(size_t) (switchPointCount - 1)].sampleOffset);

    if (switchPointCount < maxSwitchPointsPerBlock)
    {
        switchPoints[(size_t) switchPointCount++] = { sampleOffset, input };
    }
    else
    {
        // Out of room (never in practice): the last point moves to the
        // newest input, so the block still ends on the right one.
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
    // DESIGN NOTE, MIDI routing pass: one segment per input that was active
    // during this block, each passing only its own events in [start, end).
    // The old copy took the input active at the END of the block for the
    // WHOLE block, so a mid-block switch played the incoming input's early
    // events too soon, dropped the outgoing input's last ones, and the
    // forced release at the switch could cut a note the incoming input had
    // just started on the same pitch.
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
    // Exactly the Stop path's reset: trigger index 0, nothing armed. The
    // lane takes over from live mode too.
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
        // DESIGN NOTE: "keep the current input" for Manual/Random. Coming
        // out of an Off segment there is no current input, so keep the one
        // that was active before Off instead (the first declared input if
        // there never was one), rather than staying silent until a grid
        // boundary happens to resolve something.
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

    // A disconnected input's device can never send the matching note-off
    // for whatever it left sounding - notifyInputDisconnected() requested
    // this flush from the message thread when that happened. Handled here,
    // before the playhead-availability check below, so it still fires even
    // if the transport has no position this block (same rationale as the
    // stopped-transport release loop further down, just triggered by a
    // graph edit instead of Stop).
    if (pendingForceRelease.exchange (false, std::memory_order_acq_rel))
        releaseSounding (0, midiOut);

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
        return;   // no host position available - stay silent rather than guess

    const auto ppqOpt = position->getPpqPosition();
    const auto bpmOpt = position->getBpm();
    if (! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
        return;

    const bool isPlayingNow = position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, buffer.getNumSamples());
    changeReporter.beginBlock (currentActiveInput);   // automation record

    const bool scheduleChanged = state->schedules.acquireLatest();
    const auto& schedule = state->schedules.readBuffer();

    // The schedule changed under us (a fresh setSwitchState() call) -
    // re-validate that whatever's currently "active" still exists in the
    // new input set, same "pattern changed, discard stale identity" contract
    // PianoRollProcessor::processBlock uses for a fresh pattern.
    if (scheduleChanged || scheduleResetPending)
    {
        scheduleResetPending = false;

        // Any schedule change (step edit, mode change, input add/remove, grid
        // change) invalidates Trigger's old step position - so always restart
        // it here, not only when the active input vanished (a stale index
        // pointing into an old step list landed on the wrong input).
        //
        // Restart AT step 0: triggerStepIndex == 0 means "already ON step 0",
        // not the old -1 "before step 0" sentinel, which made Trigger mode
        // eat its first Note On. Sequence keeps no step pointer at all: the
        // block below re-derives its step from the song position.
        triggerStepIndex = 0;
        triggerArmedStepIndex = -1;   // discard any arm from before the edit

        // Leaving or entering Sequence mode ends live.
        if (schedule.mode != lastSeenMode)
            sequenceLive = false;
        lastSeenMode = schedule.mode;

        bool stillExists = false;
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == currentActiveInput)
                stillExists = true;

        // Trigger restarts at its own authored step 0; Manual/Random/Sequence
        // keep whatever's active unless it no longer exists.
        PortId desiredActive = currentActiveInput;
        if (! stillExists)
            desiredActive = schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0;
        if (schedule.mode == MidiSwitchMode::Trigger && schedule.rotationCount > 0)
            desiredActive = schedule.rotation[(size_t) 0].inputPort;

        // Arrangement panel: inside an Input or Off segment the lane, not
        // the Mode, decides the input, so a schedule edit must not move it.
        // A removed input still falls back, and Off stays Off.
        if (laneFollower.isHoldingInputOrOff())
            desiredActive = (currentActiveInput == 0 || stillExists) ? currentActiveInput
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);

        // A stopped node stays stopped through any schedule edit.
        if (stoppedByUser)
            desiredActive = 0;

        if (desiredActive != currentActiveInput)
        {
            // Release the outgoing input's notes, pedals and bend. At sample
            // 0, before anything this block passes.
            releaseSounding (0, midiOut);

            currentActiveInput = desiredActive;
        }

        activeInput.store (currentActiveInput, std::memory_order_relaxed);
    }

    const int numSamples = buffer.getNumSamples();

    if (! isPlayingNow || schedule.inputPortCount <= 0)
    {
        // Stop transition (not just "currently stopped"): Trigger's own step
        // pointer resets to the sequence's first step, exactly the way
        // LfoProcessor/NoiseModulatorProcessor's own phase resets to 0 on
        // Stop - so resuming Play always restarts the authored sequence from
        // its own beginning rather than wherever it happened to be paused.
        // Manual/Random have no well-defined "first step" to reset to, so
        // they're left exactly as they were.
        if (! isPlayingNow && wasPlayingLastBlock && schedule.mode == MidiSwitchMode::Trigger)
        {
            triggerStepIndex = 0;
            triggerArmedStepIndex = -1;   // discard any arm from before Stop

            const PortId firstStepInput = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
            if (firstStepInput != 0 && ! stoppedByUser)
                currentActiveInput = firstStepInput;
        }

        // Sequence follows the playhead even while stopped, so a seek shows
        // (and Play starts on) the step at the new position. Everything
        // sounding is released just below anyway.
        if (! isPlayingNow && schedule.mode == MidiSwitchMode::Sequence && ! sequenceLive && ! stoppedByUser)
        {
            const PortId stepInput = sequenceInputAt (schedule, *ppqOpt);
            if (stepInput != 0)
                currentActiveInput = stepInput;
        }

        wasPlayingLastBlock = isPlayingNow;
        sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);

        // Arrangement panel: the next Play enters its segment from scratch.
        laneFollower.reset();

        // Stopped, or nothing wired in yet: release whatever's sounding
        // once and stay silent - same rationale PianoRollProcessor::
        // processBlock's own stopped branch documents (a frozen ppq would
        // otherwise make every block re-evaluate the same window).
        releaseSounding (0, midiOut);

        activeInput.store (currentActiveInput, std::memory_order_relaxed);
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
        return;
    }

    wasPlayingLastBlock = true;

    // Every switch from here on is a switch point for this block's copy.
    blockStartInput = currentActiveInput;
    switchPointCount = 0;

    const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
    const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
    const double gridLengthBeats = schedule.gridLengthBeats;

    // Sample offset, within this block, of a grid-boundary crossing - shared
    // by EVERY mode, Trigger included (see GraphTypes.h's MidiSwitchMode
    // comment: a Trigger In Note On only arms the next step, committed here
    // exactly like a manual click-to-queue).
    //
    // Detection is an integer grid-index comparison between the block's
    // start and end ppq, NOT the older `fmod(ppq, grid) + blockBeats >=
    // grid` sum (numerically fragile when a boundary lands exactly on a
    // block edge, e.g. grid = 8 beats == 375 blocks at 48kHz/120bpm/512
    // samples). Crucially, the block's END ppq is reconstructed from the
    // playhead's absolute sample position (getTimeInSamples), NOT computed
    // as startPpq + blockBeats: those two expressions round differently in
    // floating point — the playhead re-derives its ppq fresh each block as
    // `samples / sampleRate * bpm / 60`, so `startPpq + blockBeats` can sit
    // one ulp short of the playhead's own next-block start ppq, flooring to
    // the same grid index and silently dropping a boundary that lands near
    // a block edge. A dropped boundary leaves a Rotation step overstaying
    // by a whole grid unit at certain tempos/buffer sizes (e.g. 90 or
    // 128 bpm at 48kHz/512). Reconstructing both ppq ends from the same
    // absolute-sample formula the playhead uses makes each block's end
    // index EXACTLY equal the next block's start index, so the per-block
    // counts telescope and no boundary is ever dropped.
    // Under a tempo map the same telescoping comes from the transport's own
    // ppqAtSample() instead: see BlockPpq.h.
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

    // --- Arrangement panel: follow this node's lane, if it has one ---
    //
    // Each segment the block enters is applied at its own sample offset:
    // Input switches, Off releases and passes nothing, Auto restarts the
    // node's own scheduler. The node's Mode logic below then runs only when
    // the segment in effect at the end of the block is Auto, and only for
    // grid boundaries from that Auto segment's start on. A node with no
    // lane gets laneEntryCount == 0, autoStartOffset == 0 and
    // modeLogicRuns == true: byte for byte the old behavior.
    //
    // Each entry is a switch point: the copy at the end of the block hands
    // over from one input to the next at the entry's own sample.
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

    // DESIGN NOTE: a lane that stops following while Off (detached, removed
    // from the arrangement, or the song emptied) would otherwise leave the
    // node silent until some grid boundary resolved an input. Bring back
    // the input that was active before Off instead.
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

    // A whole-bar grid counts real bars through the meter map (BlockPpq.h).
    const auto crossing = findGridCrossing (playHead, modeStartPpq, blockEndPpq, gridLengthBeats);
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
        // Inside an Input or Off segment: no Mode logic, no grid switches,
        // and Trigger In note-ons are ignored (consumed so they can't
        // replay once an Auto segment starts). A manual queue stays pending.
        state->triggerSlot.read();
        state->triggerSlot.consume();
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else if (schedule.mode == MidiSwitchMode::Trigger)
    {
        // Manual override still works as a one-off (see MidiSwitchMode's own
        // comment) and still lands immediately at sample 0 rather than
        // waiting for a grid boundary - unlike the Trigger In note handling
        // below, this path is unchanged. (Arrangement panel: at the Auto
        // segment's own start when one began inside this block.)
        const auto queuedManual = state->manualQueue.exchange (0, std::memory_order_acq_rel);
        if (queuedManual == switchStopPortId)
        {
            // Stop pick lands as immediately as an input pick in this mode.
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

        // A Trigger In Note On now ARMS the next rotation step instead of
        // switching immediately - reported bug: triggering ignored the grid
        // entirely, landing wherever in the bar the Note On happened to
        // arrive. Committed at the next grid boundary below, exactly like
        // Manual mode's own click-to-queue. Several Note Ons landing before
        // that boundary compound (each arms one further step past whatever's
        // already armed), preserving the old "one Note On = one step"
        // invariant, just deferred to the boundary.
        const auto& triggerSlotData = state->triggerSlot.read();
        for (int i = 0; i < triggerSlotData.count; ++i)
        {
            const auto& e = triggerSlotData.events[(size_t) i];
            if (! e.isNoteOn() || schedule.rotationCount <= 0 || stoppedByUser)
                continue;   // a stopped node ignores Trigger In until an input is picked

            const int fromIndex = triggerArmedStepIndex >= 0 ? triggerArmedStepIndex : triggerStepIndex;
            triggerArmedStepIndex = (fromIndex + 1) % schedule.rotationCount;
        }

        // Consume the slot so a skipped capture block can't replay this
        // block's note-ons into a second advance — see MidiSwitchInputExchange::
        // consume()'s own comment.
        state->triggerSlot.consume();

        if (crossed && triggerArmedStepIndex >= 0)
        {
            triggerStepIndex = triggerArmedStepIndex;
            triggerArmedStepIndex = -1;
            switchActiveInput (schedule.rotation[(size_t) triggerStepIndex].inputPort, crossingSampleOffset, midiOut);
        }

        // Surfaces the armed-but-not-yet-committed step to the UI the same
        // way a manual queue already does (MidiSwitchNode.tsx's own "pending"
        // highlight reads this generically, with no Trigger-specific code
        // needed) - falls back to any genuine manual queue still in flight.
        pendingInput.store (triggerArmedStepIndex >= 0
                                 ? schedule.rotation[(size_t) triggerArmedStepIndex].inputPort
                                 : state->manualQueue.load (std::memory_order_relaxed),
                             std::memory_order_relaxed);
    }
    else if (schedule.mode == MidiSwitchMode::Sequence)
    {
        // Sequence: the step comes from the song position (SwitchSequence.h),
        // not from counting grid crossings. While following, the block first
        // moves to the step in effect at its start (after a seek, an edit,
        // resuming from live), then switches at every step boundary inside
        // it, each at its own sample offset. A queued pick lands on the first
        // Quantize boundary instead, in order with the step boundaries; it
        // puts the node live (GraphTypes.h's MidiSwitchMode comment).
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
            const bool stepInBlock = startInput != 0 && stepEnd <= blockEndPpq;   // (start, end], like a Quantize crossing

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
            // A block can span MORE than one grid boundary when the grid is
            // shorter than a block (the 1/4-beat grid at a large buffer and a
            // fast tempo). Run the resolution once per boundary actually
            // crossed, not once per block: Random re-picks and a manual queue
            // fall out of the same loop (a manual queue is exchange()d to 0
            // on its first boundary, so later boundaries in the block see
            // nothing queued). For the common one-boundary-per-block case this
            // loop runs exactly once.
            const int boundariesCrossed = crossing.count;

            for (int b = 0; b < boundariesCrossed; ++b)
            {
                const auto queuedPeek = state->manualQueue.load (std::memory_order_relaxed);

                // Stopped: Mode logic stays paused, only a new pick resolves.
                if (stoppedByUser && queuedPeek == 0)
                    continue;

                if (queuedPeek != 0 || schedule.mode == MidiSwitchMode::Random)
                    nextActiveInput = resolveNextInput (schedule);
            }
        }

        // Mirror whatever's actually still queued: resolveNextInput() above
        // already exchange()s manualQueue back to 0 the moment a crossing
        // consumes it, so re-reading it here (rather than force-zeroing
        // unconditionally) is what lets a manual queue click stay visible as
        // "pending" for every block between the click and the next grid
        // boundary - previously this unconditionally zeroed every block, so a
        // queued switch never stayed visible for even one frame while playing.
        pendingInput.store (state->manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);

        if (stoppedByUser)
            switchToOff (crossingSampleOffset, midiOut);
        else
            switchActiveInput (nextActiveInput, crossingSampleOffset, midiOut);
    }

    sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);

    // Each event leaves from the input active at its own sample; see
    // copyActiveInputEvents. The input processors run before this one in
    // the same pass (the ordering connection, see acceptsMidi()).
    copyActiveInputEvents (numSamples, midiOut);

    // Automation record: report this block's landing, if any.
    changeReporter.endBlock (currentActiveInput, blockStartPpq, samplesPerBeat);
}

} // namespace loom
