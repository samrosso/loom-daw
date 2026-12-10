#include "AudioSwitchProcessor.h"
#include "BlockPpq.h"
#include "../Graph/ModulationRouter.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    constexpr float halfPi = juce::MathConstants<float>::halfPi;

    // Bounds switches per block: fixed array, no allocation.
    constexpr int maxSwitchEventsPerBlock = 64;
}

juce::AudioProcessor::BusesProperties AudioSwitchProcessor::busesFor (Signal signalKind)
{
    // Control: no audio buses, see MathProcessor.cpp.
    if (signalKind == Signal::Control)
        return {};

    return BusesProperties()
        .withInput ("In", juce::AudioChannelSet::discreteChannels (maxInputs * 2))
        .withOutput ("Out", juce::AudioChannelSet::stereo());
}

AudioSwitchProcessor::AudioSwitchProcessor (Signal signalKind)
    : NodeProcessorBase (busesFor (signalKind)),
      signal (signalKind)
{
    random.setSeedRandomly();
}

void AudioSwitchProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    for (auto& in : controlInputs)
        in.prepare (sampleRate, samplesPerBlock);
    controlOutputLive = false;

    currentSampleRate = sampleRate;
    fadeSecondsThisBlock = static_cast<double> (fadeSeconds.load (std::memory_order_relaxed));
    scheduleResetPending = true;
    currentActiveInput = 0;
    triggerStepIndex = 0;
    triggerArmedStepIndex = -1;
    sequenceLive = false;
    sequenceLiveFlag.store (false, std::memory_order_relaxed);
    wasPlayingLastBlock = false;
    activeInput.store (0, std::memory_order_relaxed);
    pendingInput.store (0, std::memory_order_relaxed);
    laneFollower.reset();
    jumpDetector.reset();
    lastNonOffInput = 0;

    for (auto& rail : rails)
    {
        rail.port = 0;
        rail.risingToOne = false;
        rail.phase.reset (sampleRate, fadeSecondsThisBlock);
        rail.phase.setCurrentAndTargetValue (0.0f);
    }
}

void AudioSwitchProcessor::releaseResources() {}

void AudioSwitchProcessor::publishSchedule (const ScheduleSnapshot& next) noexcept
{
    paramMode.store (next.mode, std::memory_order_relaxed);
    paramGridBeats.store (next.gridLengthBeats, std::memory_order_relaxed);
    schedules.writeBuffer() = next;
    schedules.publish();
}

void AudioSwitchProcessor::setParamValue (uint32_t paramId, float value)
{
    // Fade is a plain atomic. Not part of the schedule snapshot.
    if (paramId == fadeMsParamId)
    {
        fadeSeconds.store (juce::jlimit (0.0f, maxFadeMs, value) / 1000.0f, std::memory_order_relaxed);
        return;
    }

    // ModSwitch inputs: router delivery, else the base value.
    if (isInputParamId (paramId))
    {
        controlInputs[(size_t) (paramId - inputParamBase - 1)].setTargetValue (juce::jlimit (-1.0f, 1.0f, value));
        return;
    }

    // Atomics only: automation calls this on audio.
    if (paramId == modeParamId)
        paramMode.store (static_cast<AudioSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (value)))),
                         std::memory_order_relaxed);
    else if (paramId == gridDivisionParamId)
        paramGridBeats.store (juce::jmax (0.0625, static_cast<double> (value)), std::memory_order_relaxed);
}

void AudioSwitchProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (isInputParamId (paramId))
        controlInputs[(size_t) (paramId - inputParamBase - 1)].pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void AudioSwitchProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (isInputParamId (paramId))
        controlInputs[(size_t) (paramId - inputParamBase - 1)].setModulationMode (mode);
}

void AudioSwitchProcessor::setSwitchState (AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                                           const std::vector<AudioSwitchRotationStep>& rotation,
                                           const std::vector<AudioSwitchInputWeight>& weights,
                                           const std::vector<PortId>& inputPorts)
{
    ScheduleSnapshot snapshot;
    snapshot.mode = mode;

    // The grid is a fraction of a beat.
    const double beats = gridDenominator > 0 ? static_cast<double> (gridNumerator) / static_cast<double> (gridDenominator)
                                              : 4.0;
    snapshot.gridLengthBeats = juce::jmax (0.0625, beats);

    snapshot.rotationCount = juce::jmin (static_cast<int> (rotation.size()), ScheduleSnapshot::maxRotationSteps);
    for (int i = 0; i < snapshot.rotationCount; ++i)
        snapshot.rotation[(size_t) i] = { rotation[(size_t) i].inputPort,
                                          snapSequenceStepBeats (rotation[(size_t) i].lengthBeats) };

    snapshot.weightCount = juce::jmin (static_cast<int> (weights.size()), maxInputs);
    for (int i = 0; i < snapshot.weightCount; ++i)
        snapshot.weights[(size_t) i] = { weights[(size_t) i].inputPort, juce::jmax (0.0f, weights[(size_t) i].weight) };

    snapshot.inputPortCount = juce::jmin (static_cast<int> (inputPorts.size()), maxInputs);
    for (int i = 0; i < snapshot.inputPortCount; ++i)
        snapshot.inputPorts[(size_t) i] = inputPorts[(size_t) i];

    publishSchedule (snapshot);
}

void AudioSwitchProcessor::queueInput (PortId inputPort) noexcept
{
    manualQueue.store (inputPort, std::memory_order_release);
}

PortId AudioSwitchProcessor::resolveNextInput (const ScheduleSnapshot& schedule) noexcept
{
    if (schedule.inputPortCount <= 0)
        return 0;

    // Manual queue wins in any mode, consumed once.
    const auto queued = manualQueue.exchange (0, std::memory_order_acq_rel);
    if (queued == switchStopPortId)
    {
        // Stop pick: the caller sees stoppedByUser and fades to silence.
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

    if (schedule.mode == AudioSwitchMode::Random)
    {
        // No weights yet must still randomize uniformly.
        if (schedule.weightCount <= 0)
            return schedule.inputPortCount > 0 ? schedule.inputPorts[(size_t) random.nextInt (schedule.inputPortCount)] : 0;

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

PortId AudioSwitchProcessor::sequenceInputAt (const ScheduleSnapshot& schedule, double ppq, double* stepEndBeat) const noexcept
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

void AudioSwitchProcessor::snapRailsTo (PortId port) noexcept
{
    for (int r = 0; r < numRails; ++r)
    {
        rails[(size_t) r].port = 0;
        rails[(size_t) r].risingToOne = false;
        rails[(size_t) r].phase.reset (currentSampleRate, fadeSecondsThisBlock);
        rails[(size_t) r].phase.setCurrentAndTargetValue (0.0f);
    }

    // Port 0 means Off: all rails idle.
    if (port != 0)
    {
        rails[0].port = port;
        rails[0].risingToOne = true;
        rails[0].phase.setCurrentAndTargetValue (1.0f);
        lastNonOffInput = port;
    }

    currentActiveInput = port;
    activeInput.store (currentActiveInput, std::memory_order_relaxed);
}

float AudioSwitchProcessor::railGain (const Rail& rail) const noexcept
{
    const float p = rail.phase.getCurrentValue();

    // Settled rail: gain exactly 1, no trig.
    if (rail.risingToOne && ! rail.phase.isSmoothing())
        return 1.0f;

    if (signal == Signal::Control)
        return rail.risingToOne ? p : 1.0f - p;

    return rail.risingToOne ? std::sin (p * halfPi) : std::cos (p * halfPi);
}

void AudioSwitchProcessor::moveTo (PortId port) noexcept
{
    if (signal == Signal::Control && controlOutputLive)
    {
        if (port == 0)
            switchToSilence();
        else
            switchActiveInput (port);
        return;
    }

    snapRailsTo (port);
}

void AudioSwitchProcessor::switchToSilence() noexcept
{
    if (currentActiveInput == 0)
        return;

    for (int r = 0; r < numRails; ++r)
    {
        auto& rail = rails[(size_t) r];
        if (rail.port == currentActiveInput && rail.risingToOne)
        {
            const float p = rail.phase.getCurrentValue();
            rail.risingToOne = false;
            rail.phase.reset (currentSampleRate, fadeSecondsThisBlock);
            rail.phase.setCurrentAndTargetValue (1.0f - p);
            rail.phase.setTargetValue (1.0f);
        }
    }

    lastNonOffInput = currentActiveInput;
    currentActiveInput = 0;
    activeInput.store (0, std::memory_order_relaxed);
}

// Equal-power crossfade: In is sin, out cos.
// Role flips restart phase at `1 - p`.
// A fourth rail snaps the quietest.
void AudioSwitchProcessor::switchActiveInput (PortId next) noexcept
{
    if (next == currentActiveInput || next == 0)
        return;

    int railWithNext = -1;
    int incomingRail = -1;
    int idleRail = -1;
    for (int r = 0; r < numRails; ++r)
    {
        if (rails[(size_t) r].port == next)
            railWithNext = r;
        if (rails[(size_t) r].port == currentActiveInput && rails[(size_t) r].risingToOne)
            incomingRail = r;
        if (rails[(size_t) r].port == 0)
            idleRail = r;
    }

    // Fade out the current rail, gain preserved.
    if (incomingRail != -1)
    {
        const float p = rails[(size_t) incomingRail].phase.getCurrentValue();
        rails[(size_t) incomingRail].risingToOne = false;
        rails[(size_t) incomingRail].phase.reset (currentSampleRate, fadeSecondsThisBlock);
        rails[(size_t) incomingRail].phase.setCurrentAndTargetValue (1.0f - p);
        rails[(size_t) incomingRail].phase.setTargetValue (1.0f);
    }

    int targetRail = railWithNext;
    if (targetRail != -1)
    {
        // Target already fading out: flip back.
        const float p = rails[(size_t) targetRail].phase.getCurrentValue();
        rails[(size_t) targetRail].risingToOne = true;
        rails[(size_t) targetRail].phase.reset (currentSampleRate, fadeSecondsThisBlock);
        rails[(size_t) targetRail].phase.setCurrentAndTargetValue (1.0f - p);
        rails[(size_t) targetRail].phase.setTargetValue (1.0f);
    }
    else
    {
        if (idleRail == -1)
        {
            // All busy: snap the quietest rail.
            idleRail = 0;
            float smallestGain = std::abs (railGain (rails[0]));
            for (int r = 1; r < numRails; ++r)
            {
                const float g = std::abs (railGain (rails[(size_t) r]));
                if (g < smallestGain)
                {
                    smallestGain = g;
                    idleRail = r;
                }
            }
            rails[(size_t) idleRail].phase.setCurrentAndTargetValue (0.0f);
        }

        targetRail = idleRail;
        rails[(size_t) targetRail].port = next;
        rails[(size_t) targetRail].risingToOne = true;
        rails[(size_t) targetRail].phase.reset (currentSampleRate, fadeSecondsThisBlock);
        rails[(size_t) targetRail].phase.setCurrentAndTargetValue (0.0f);
        rails[(size_t) targetRail].phase.setTargetValue (1.0f);
    }

    currentActiveInput = next;
    lastNonOffInput = next;
    activeInput.store (currentActiveInput, std::memory_order_relaxed);
}

void AudioSwitchProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    // One fade window per block's new retargets.
    fadeSecondsThisBlock = static_cast<double> (fadeSeconds.load (std::memory_order_relaxed));

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const auto ppqOpt = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    const auto bpmOpt = position.hasValue() ? position->getBpm() : juce::Optional<double> {};
    if (! position.hasValue() || ! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
    {
        // No host position: silent. Control holds.
        if (signal == Signal::Control)
            renderControl (numSamples, nullptr, 0);
        else
            buffer.clear();
        return;
    }

    const bool isPlayingNow = position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, numSamples);
    changeReporter.beginBlock (currentActiveInput);   // automation record

    const bool published = schedules.acquireLatest();
    auto schedule = schedules.readBuffer();
    schedule.mode = paramMode.load (std::memory_order_relaxed);
    schedule.gridLengthBeats = paramGridBeats.load (std::memory_order_relaxed);
    const bool scheduleChanged = published || schedule.mode != appliedMode || schedule.gridLengthBeats != appliedGridBeats;
    appliedMode = schedule.mode;
    appliedGridBeats = schedule.gridLengthBeats;

    // Re-validate the active input after a schedule change.
    // Hard-snap: the old input may be unwired.
    if (scheduleChanged || scheduleResetPending)
    {
        scheduleResetPending = false;

        // Any schedule change restarts Trigger's step pointer.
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
        if (schedule.mode == AudioSwitchMode::Trigger && schedule.rotationCount > 0)
            desiredActive = schedule.rotation[(size_t) 0].inputPort;

        // Lane Input and Off segments decide the input.
        if (laneFollower.isHoldingInputOrOff())
            desiredActive = (currentActiveInput == 0 || stillExists) ? currentActiveInput
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);

        // A stopped node stays stopped through any schedule edit.
        if (stoppedByUser)
            desiredActive = 0;

        if (desiredActive != currentActiveInput)
            moveTo (desiredActive);
    }

    if (! isPlayingNow || schedule.inputPortCount <= 0)
    {
        // Stop resets Trigger's step pointer.
        if (! isPlayingNow && wasPlayingLastBlock && schedule.mode == AudioSwitchMode::Trigger)
        {
            triggerStepIndex = 0;
            triggerArmedStepIndex = -1;   // discard any arm from before Stop

            const PortId firstStepInput = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
            if (firstStepInput != 0 && ! stoppedByUser)
                moveTo (firstStepInput);
        }

        // Sequence follows seeks even while stopped.
        if (! isPlayingNow && schedule.mode == AudioSwitchMode::Sequence && ! sequenceLive && ! stoppedByUser)
        {
            const PortId stepInput = sequenceInputAt (schedule, *ppqOpt);
            if (stepInput != 0 && stepInput != currentActiveInput)
                moveTo (stepInput);
        }

        wasPlayingLastBlock = isPlayingNow;
        laneFollower.reset();   // next Play enters its segment afresh

        activeInput.store (currentActiveInput, std::memory_order_relaxed);
        pendingInput.store (manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
        sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);
        if (signal == Signal::Control)
            renderControl (numSamples, nullptr, 0);   // holds through Stop, finishes any glide
        else
            buffer.clear();
        return;
    }

    const bool justStartedPlaying = ! wasPlayingLastBlock;
    wasPlayingLastBlock = true;

    // Collect switch events by offset before rendering.
    std::array<SwitchEvent, maxSwitchEventsPerBlock> events;
    int eventCount = 0;

    const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
    const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
    const double gridLengthBeats = schedule.gridLengthBeats;

    // Exact grid crossing, see MidiSwitchOutputProcessor::processBlock.
    // End ppq comes from sample position, avoiding drift.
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
    // Entered segments switch at their offsets. Port 0 is Off.
    // Mode logic runs only in a trailing Auto segment.
    const bool laneChanged = arrangementLane.acquireLatest();
    const auto& lane = arrangementLane.latest();
    const bool wasFollowingLane = laneFollower.isFollowing();
    std::array<ArrangementLaneFollower::Entry, ArrangementLaneFollower::maxEntriesPerBlock> laneEntries;
    const int laneEntryCount = laneFollower.process (lane, laneChanged, blockStartPpq, blockEndPpq,
                                                     samplesPerBeat, numSamples, jumped, laneEntries);
    int autoStartOffset = 0;

    // Rails move later, so track the input here.
    PortId runningAfterLane = currentActiveInput;

    auto inputExists = [&schedule] (PortId port)
    {
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == port)
                return true;
        return false;
    };

    // DESIGN NOTE: first block after Play snaps, no crossfade.
    // Fading would leak 8ms of the wrong input.
    // Control stayed live, so it glides.
    auto queueLaneSwitch = [&] (int offset, PortId port)
    {
        // A seek may land one sample early.
        if (justStartedPlaying && offset <= 1 && signal == Signal::Audio)
        {
            snapRailsTo (port);
            runningAfterLane = port;
            return;
        }
        if (port != runningAfterLane && eventCount < maxSwitchEventsPerBlock)
        {
            events[(size_t) eventCount++] = { offset, port };
            runningAfterLane = port;
        }
    };

    for (int e = 0; e < laneEntryCount; ++e)
    {
        const auto& entry = laneEntries[(size_t) e];
        if (entry.kind == LaneSegmentKind::Input)
        {
            if (inputExists (entry.inputPort))
            {
                stoppedByUser = false;   // the lane takes over from a Stop pick
                queueLaneSwitch (entry.sampleOffset, entry.inputPort);
            }
        }
        else if (entry.kind == LaneSegmentKind::Off)
        {
            queueLaneSwitch (entry.sampleOffset, 0);
        }
        else
        {
            // Stop-style scheduler reset, then each mode's start input.
            stoppedByUser = false;   // the lane beats a Stop pick.
            sequenceLive = false;    // and live mode.
            triggerStepIndex = 0;
            triggerArmedStepIndex = -1;

            const PortId firstDeclared = schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0;
            PortId target;
            if (schedule.mode == AudioSwitchMode::Sequence)
                target = sequenceInputAt (schedule, blockStartPpq + static_cast<double> (entry.sampleOffset) / samplesPerBeat);
            else if (schedule.mode == AudioSwitchMode::Trigger)
                target = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort : firstDeclared;
            else
                target = runningAfterLane != 0 ? runningAfterLane : (lastNonOffInput != 0 ? lastNonOffInput : firstDeclared);
            if (! inputExists (target))
                target = firstDeclared;

            queueLaneSwitch (entry.sampleOffset, target);
            autoStartOffset = entry.sampleOffset;
        }
    }

    // Releasing an Off lane restores the prior input.
    if (wasFollowingLane && ! laneFollower.isFollowing() && runningAfterLane == 0 && schedule.inputPortCount > 0
        && ! stoppedByUser)
        queueLaneSwitch (0, inputExists (lastNonOffInput) ? lastNonOffInput : schedule.inputPorts[0]);

    const bool modeLogicRuns = ! laneFollower.isHoldingInputOrOff();
    const double modeStartPpq = blockStartPpq + static_cast<double> (autoStartOffset) / samplesPerBeat;

    // Whole-bar grids count real bars, see BlockPpq.h.
    // A wrap onto a grid line still crosses it.
    const double crossFromPpq = jumped && autoStartOffset == 0 ? modeStartPpq - 1.0 / samplesPerBeat : modeStartPpq;
    const auto crossing = findGridCrossing (playHead, crossFromPpq, blockEndPpq, gridLengthBeats);
    const bool crossed = modeLogicRuns && crossing.crossed;

    if (! modeLogicRuns)
    {
        // Lane holds: ignore Trigger In, keep manual queue.
        midi.clear();
        pendingInput.store (manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else if (schedule.mode == AudioSwitchMode::Trigger)
    {
        // Manual override lands at the Auto segment's start.
        const auto queuedManual = manualQueue.exchange (0, std::memory_order_acq_rel);
        if (queuedManual == switchStopPortId)
        {
            // Stop pick lands immediately here too.
            stoppedByUser = true;
            triggerArmedStepIndex = -1;
            if (eventCount < maxSwitchEventsPerBlock)
                events[(size_t) eventCount++] = { autoStartOffset, 0 };
        }
        else if (queuedManual != 0)
        {
            bool exists = false;
            for (int i = 0; i < schedule.inputPortCount; ++i)
                if (schedule.inputPorts[(size_t) i] == queuedManual)
                    exists = true;

            if (exists)
                stoppedByUser = false;
            if (exists && eventCount < maxSwitchEventsPerBlock)
                events[(size_t) eventCount++] = { autoStartOffset, queuedManual };
        }

        // Note On ARMS the next step until the grid.
        // Several before a boundary compound.
        for (const auto metadata : midi)
        {
            const auto msg = metadata.getMessage();
            if (! msg.isNoteOn() || schedule.rotationCount <= 0 || stoppedByUser)
                continue;   // stopped: Trigger In waits for a pick

            const int fromIndex = triggerArmedStepIndex >= 0 ? triggerArmedStepIndex : triggerStepIndex;
            triggerArmedStepIndex = (fromIndex + 1) % schedule.rotationCount;
        }

        // Consume events so a reused buffer can't replay.
        midi.clear();

        if (crossed && triggerArmedStepIndex >= 0)
        {
            const double nextBoundaryBeat = crossing.boundaryBeat;
            const double beatsToBoundary = nextBoundaryBeat - blockStartPpq;
            const int crossingSampleOffset = juce::jlimit (0, numSamples - 1,
                static_cast<int> (std::lround (beatsToBoundary * samplesPerBeat)));

            triggerStepIndex = triggerArmedStepIndex;
            triggerArmedStepIndex = -1;
            if (eventCount < maxSwitchEventsPerBlock)
                events[(size_t) eventCount++] = { crossingSampleOffset, schedule.rotation[(size_t) triggerStepIndex].inputPort };
        }

        // Show the armed step like a manual queue.
        pendingInput.store (triggerArmedStepIndex >= 0
                                 ? schedule.rotation[(size_t) triggerArmedStepIndex].inputPort
                                 : manualQueue.load (std::memory_order_relaxed),
                             std::memory_order_relaxed);
    }
    else if (schedule.mode == AudioSwitchMode::Sequence)
    {
        // Sequence: step comes from song position.
        // A queued pick lands on the Quantize boundary.
        auto offsetOf = [&] (double beat)
        {
            return juce::jlimit (0, numSamples - 1, static_cast<int> (std::lround ((beat - blockStartPpq) * samplesPerBeat)));
        };

        PortId runningActive = runningAfterLane;
        auto emit = [&] (int offset, PortId port)
        {
            if (port != runningActive && eventCount < maxSwitchEventsPerBlock)
            {
                events[(size_t) eventCount++] = { offset, port };
                runningActive = port;
            }
        };

        bool following = ! sequenceLive && ! stoppedByUser;
        double stepEnd = 0.0;
        const double startProbePpq = justStartedPlaying ? modeStartPpq + 1.0 / samplesPerBeat : modeStartPpq;
        const PortId startInput = sequenceInputAt (schedule, startProbePpq, &stepEnd);

        if (following && startInput != 0 && startInput != runningActive)
        {
            // Play start: no fade, audio only.
            if (justStartedPlaying && autoStartOffset == 0 && eventCount == 0 && signal == Signal::Audio)
            {
                snapRailsTo (startInput);
                runningActive = startInput;
            }
            else
            {
                emit (autoStartOffset, startInput);
            }
        }

        const bool queueLands = crossed && manualQueue.load (std::memory_order_relaxed) != 0;
        bool queueDone = ! queueLands;
        const double queueBeat = queueLands ? crossing.boundaryAt (0) : 0.0;

        for (int guard = 0; guard < maxSwitchEventsPerBlock; ++guard)
        {
            const bool stepInBlock = startInput != 0 && stepEnd <= blockEndPpq;   // `(start, end]`

            if (! queueDone && (! stepInBlock || queueBeat <= stepEnd))
            {
                queueDone = true;
                const auto queued = manualQueue.exchange (0, std::memory_order_acq_rel);
                if (queued == switchResumeSequencePortId)
                {
                    sequenceLive = false;
                    stoppedByUser = false;
                    following = true;
                    emit (offsetOf (queueBeat), sequenceInputAt (schedule, queueBeat));
                }
                else if (queued == switchStopPortId)
                {
                    sequenceLive = true;
                    stoppedByUser = true;
                    following = false;
                    emit (offsetOf (queueBeat), 0);
                }
                else if (queued != 0 && inputExists (queued))
                {
                    sequenceLive = true;
                    stoppedByUser = false;
                    following = false;
                    emit (offsetOf (queueBeat), queued);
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
                emit (offsetOf (boundary), stepInput);
        }

        pendingInput.store (manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else
    {
        if (crossed)
        {
            // One event per crossed boundary, else steps overstay.
            // `runningActive` keeps switch-and-return within a block.
            const int boundariesCrossed = crossing.count;
            PortId runningActive = runningAfterLane;   // after any lane switch queued above

            for (int b = 0; b < boundariesCrossed; ++b)
            {
                const double boundaryBeat = crossing.boundaryAt (b);
                const double beatsToBoundary = boundaryBeat - blockStartPpq;
                const int boundarySampleOffset = juce::jlimit (0, numSamples - 1,
                    static_cast<int> (std::lround (beatsToBoundary * samplesPerBeat)));

                const auto queuedPeek = manualQueue.load (std::memory_order_relaxed);

                // Stopped: only a new pick resolves.
                if (stoppedByUser && queuedPeek == 0)
                    continue;

                if (queuedPeek != 0 || schedule.mode == AudioSwitchMode::Random)
                {
                    const auto next = resolveNextInput (schedule);
                    if (stoppedByUser)
                    {
                        // Stop pick landed on this boundary: fade to silence.
                        if (runningActive != 0 && eventCount < maxSwitchEventsPerBlock)
                            events[(size_t) eventCount++] = { boundarySampleOffset, 0 };
                        runningActive = 0;
                    }
                    else if (next != 0 && next != runningActive && eventCount < maxSwitchEventsPerBlock)
                    {
                        events[(size_t) eventCount++] = { boundarySampleOffset, next };
                        runningActive = next;
                    }
                }
            }
        }

        pendingInput.store (manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }

    sequenceLiveFlag.store (sequenceLive, std::memory_order_relaxed);

    if (signal == Signal::Control)
    {
        renderControl (numSamples, events.data(), eventCount);
        changeReporter.endBlock (currentActiveInput, blockStartPpq, samplesPerBeat);   // automation record
        return;
    }

    if (eventCount == 0 && renderSettledBlock (buffer, numSamples))
    {
        changeReporter.endBlock (currentActiveInput, blockStartPpq, samplesPerBeat);   // automation record
        return;
    }

    // Per-sample render loop applying switches at their offsets.
    // Read inputs BEFORE writing: channels 0 and 1 alias.
    int nextEvent = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        while (nextEvent < eventCount && events[(size_t) nextEvent].sampleOffset == i)
        {
            // Port 0: Off segment or Stop pick.
            const auto port = events[(size_t) nextEvent++].port;
            if (port == 0)
                switchToSilence();
            else
                switchActiveInput (port);
            changeReporter.noteSwitch (i);   // automation record
        }

        std::array<float, numRails> railL {};
        std::array<float, numRails> railR {};

        for (int r = 0; r < numRails; ++r)
        {
            if (rails[(size_t) r].port == 0)
                continue;

            const int chL = static_cast<int> (rails[(size_t) r].port - 1) * 2;
            const int chR = chL + 1;
            railL[(size_t) r] = chL < numChannels ? buffer.getSample (chL, i) : 0.0f;
            railR[(size_t) r] = chR < numChannels ? buffer.getSample (chR, i) : 0.0f;
        }

        float outL = 0.0f;
        float outR = 0.0f;

        for (int r = 0; r < numRails; ++r)
        {
            if (rails[(size_t) r].port == 0)
                continue;

            // Read phase BEFORE advancing, matching switchActiveInput()'s math.
            const float gain = railGain (rails[(size_t) r]);

            outL += railL[(size_t) r] * gain;
            outR += railR[(size_t) r] * gain;

            rails[(size_t) r].phase.getNextValue();

            // Finished fade-outs free their rail.
            if (! rails[(size_t) r].risingToOne && ! rails[(size_t) r].phase.isSmoothing())
                rails[(size_t) r].port = 0;
        }

        buffer.setSample (0, i, outL);
        if (numChannels > 1)
            buffer.setSample (1, i, outR);
    }

    // Automation record: report this block's landing, if any.
    changeReporter.endBlock (currentActiveInput, blockStartPpq, samplesPerBeat);
}

bool AudioSwitchProcessor::renderSettledBlock (juce::AudioBuffer<float>& buffer, int numSamples) noexcept
{
    const int numChannels = buffer.getNumChannels();
    if (numChannels < 1)
        return false;

    const Rail* active = nullptr;
    for (const auto& rail : rails)
    {
        if (rail.port == 0)
            continue;
        if (active != nullptr || ! rail.risingToOne || rail.phase.isSmoothing())
            return false;
        active = &rail;
    }

    // `+ 0.0f` matches the loop's `0.0f + x * 1.0f` for negative zero.
    const int chL = active != nullptr ? static_cast<int> (active->port - 1) * 2 : -1;
    const int chR = chL + 1;
    const float* const srcL = chL >= 0 && chL < numChannels ? buffer.getReadPointer (chL) : nullptr;
    const float* const srcR = chL >= 0 && chR < numChannels ? buffer.getReadPointer (chR) : nullptr;
    float* const dstL = buffer.getWritePointer (0);
    float* const dstR = numChannels > 1 ? buffer.getWritePointer (1) : nullptr;

    if (srcL != nullptr)
        for (int i = 0; i < numSamples; ++i)
            dstL[i] = srcL[i] + 0.0f;
    else
        juce::FloatVectorOperations::clear (dstL, numSamples);

    if (dstR != nullptr)
    {
        if (srcR != nullptr)
            for (int i = 0; i < numSamples; ++i)
                dstR[i] = srcR[i] + 0.0f;
        else
            juce::FloatVectorOperations::clear (dstR, numSamples);
    }

    return true;
}

void AudioSwitchProcessor::renderControl (int numSamples, const SwitchEvent* events, int eventCount) noexcept
{
    for (auto& in : controlInputs)
        in.beginBlock();

    const int toWrite = outputCell != nullptr ? juce::jmin (numSamples, SourceValueBlock::maxSamples) : 0;
    std::array<float, maxInputs> frame {};

    int nextEvent = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        while (nextEvent < eventCount && events[nextEvent].sampleOffset == i)
        {
            const auto port = events[nextEvent++].port;
            if (port == 0)
                switchToSilence();
            else
                switchActiveInput (port);
            changeReporter.noteSwitch (i);   // automation record
        }

        // Every input advances every sample, keeping ramps aligned.
        for (int k = 0; k < maxInputs; ++k)
            frame[(size_t) k] = controlInputs[(size_t) k].getNextValue();

        // Linear glide, phase read before advancing. No rail: 0.
        float out = 0.0f;
        for (auto& rail : rails)
        {
            if (rail.port == 0)
                continue;

            const int slot = static_cast<int> (rail.port) - 1;
            const float value = slot >= 0 && slot < maxInputs ? frame[(size_t) slot] : 0.0f;
            out += value * railGain (rail);

            rail.phase.getNextValue();
            if (! rail.risingToOne && ! rail.phase.isSmoothing())
                rail.port = 0;
        }

        if (i < toWrite)
            outputCell->samples[(size_t) i] = juce::jlimit (-1.0f, 1.0f, out);
    }

    if (outputCell != nullptr)
        outputCell->numSamples = toWrite;

    controlOutputLive = true;
}

} // namespace loom
