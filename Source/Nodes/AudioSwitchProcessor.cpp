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

    // At most one switch per grid crossing (Manual/Random), one per Sequence step boundary, or one
    // per Trigger In Note On this block — bounded the same way
    // MidiSwitchInputSlot::maxEvents bounds a block's captured MIDI, so
    // this array is fixed-size with no allocation.
    constexpr int maxSwitchEventsPerBlock = 64;
}

juce::AudioProcessor::BusesProperties AudioSwitchProcessor::busesFor (Signal signalKind)
{
    // Control: no audio buses at all, see MathProcessor.cpp.
    if (signalKind == Signal::Control)
        return {};

    return BusesProperties()
        .withInput ("In", juce::AudioChannelSet::discreteChannels (maxInputs * 2))
        .withOutput ("Out", juce::AudioChannelSet::stereo());
}

AudioSwitchProcessor::AudioSwitchProcessor (Signal signalKind)
    : AudioProcessor (busesFor (signalKind)),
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
    lastSchedule = next;
    schedules.writeBuffer() = next;
    schedules.publish();
}

void AudioSwitchProcessor::setParamValue (uint32_t paramId, float value)
{
    // Fade is a plain atomic, not part of the schedule snapshot.
    if (paramId == fadeMsParamId)
    {
        fadeSeconds.store (juce::jlimit (0.0f, maxFadeMs, value) / 1000.0f, std::memory_order_relaxed);
        return;
    }

    // ModSwitch inputs: router delivery (or the base value with no cable).
    if (isInputParamId (paramId))
    {
        controlInputs[(size_t) (paramId - inputParamBase - 1)].setTargetValue (juce::jlimit (-1.0f, 1.0f, value));
        return;
    }

    // Same rationale as MidiSwitchOutputProcessor::setParamValue: Mode/Grid
    // are real ParamDescriptors riding the generic setParam/ParamKnob path,
    // but this processor's own resolution logic reads them out of the
    // published schedule snapshot each block rather than as separate
    // atomics — so a bare setParam() call (e.g. undo/redo replaying just a
    // param write, with no accompanying setSwitchState() call) still needs
    // to push a full resolved snapshot, preserving whatever
    // rotation/weights/inputs the last real setSwitchState() call
    // published and changing only the one field this call is about.
    auto snapshot = lastSchedule;

    if (paramId == modeParamId)
        snapshot.mode = static_cast<AudioSwitchMode> (juce::jlimit (0, 3, static_cast<int> (std::lround (value))));
    else if (paramId == gridDivisionParamId)
        snapshot.gridLengthBeats = juce::jmax (0.0625, static_cast<double> (value));
    else
    {
        return;
    }

    publishSchedule (snapshot);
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

    // Same unit contract as MidiSwitchOutputProcessor::setSwitchState:
    // gridNumerator/gridDenominator express the grid directly as a
    // fraction of a beat.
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

    // Manual queue always wins as a one-off override, in any mode — see
    // GraphTypes.h's AudioSwitchMode comment (mirrors MidiSwitchMode's
    // own). Consumed (cleared) so it only ever lands once.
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
        // A queued input that no longer exists (port removed after it was
        // queued) is dropped cleanly: falling through to the mode's own
        // resolution below would make Rotation advance to its NEXT step
        // (early, onto the wrong input) or Random re-pick. Keep whatever's
        // already active.
        return currentActiveInput != 0 ? currentActiveInput
                                       : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
    }

    if (schedule.mode == AudioSwitchMode::Random)
    {
        // Same cold-start fix MidiSwitch's own Random branch needed: no
        // weights authored yet must still randomize uniformly, not freeze.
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

    // Manual mode: nothing automated resolves a new input - keep whatever's
    // already active (or the first declared input if nothing's active yet).
    return currentActiveInput != 0 ? currentActiveInput : schedule.inputPorts[0];
}

PortId AudioSwitchProcessor::sequenceInputAt (const ScheduleSnapshot& schedule, double ppq, double* stepEndBeat) const noexcept
{
    // Same cold-start fallback the old Rotation mode had: an empty authored
    // list still walks every declared input instead of freezing.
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

    // port 0 (Off, arrangement panel) leaves every rail idle: silence.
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

    // A settled fading-in rail is the steady state: gain exactly 1, no
    // transcendental per sample (see processBlock's render loop).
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

// Equal-power multi-rail crossfade — see this file's own class comment for
// the overall design. EVERY rail ramps its own `phase` 0->1 over the same
// Fade window; a rail's applied gain is sin(phase*pi/2) while
// incoming (risingToOne, heading toward full presence) or cos(phase*pi/2)
// while outgoing (heading toward silence). Because both curves are driven
// off the SAME 0->1 shape through a different trig function, sin(phase*pi/2)
// and cos(phase*pi/2) are true mirror images of each other at every sample
// throughout the fade — that keeps summed power (sin^2+cos^2 == 1) constant
// through the WHOLE fade, unlike a plain linear amplitude crossfade.
//
// Retargeting is what lets several switches land inside one crossfade
// window without a single-sample jump. When a switch arrives:
//   - the rail carrying the CURRENT input (if any) flips to fading-out,
//   - the rail already carrying the NEW input (if any — it must be fading
//     out from an earlier switch) flips back to fading-in,
//   - otherwise an idle rail starts fresh as the new incoming rail.
// A role flip preserves the rail's exact current gain via the co-function
// identity cos(halfPi - x) == sin(x): if it was producing sin(p*halfPi)
// before, starting the flipped phase at exactly (1 - p) reproduces the same
// gain as cos((1-p)*halfPi), then ramps toward 1 (i.e. silence or full
// presence) with no jump. Three rails mean the third distinct switch inside
// one window retargets continuously instead of snapping an audible cut; a
// FOURTH switch inside one window (all three rails busy, none carrying the
// new target) falls back to snapping the quietest rail — the unavoidable
// cut is then as small as possible.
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

    // Flip the rail carrying the current input (if any) to fading-out,
    // preserving its exact gain via the co-function identity.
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
        // The new target is already on a rail (it must be fading out, since
        // next != currentActiveInput and the incoming rail carries the
        // current input). Flip it back to fading-in with gain continuity.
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
            // All rails busy and none carries the new target — a fourth
            // distinct switch inside one window. Snap the rail with the
            // smallest current gain (closest to silent) so the unavoidable
            // cut is as small as possible.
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

    // One fade window for every rail retarget in this block. A rail already
    // mid-fade keeps the window it started with.
    fadeSecondsThisBlock = static_cast<double> (fadeSeconds.load (std::memory_order_relaxed));

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const auto ppqOpt = position.hasValue() ? position->getPpqPosition() : juce::Optional<double> {};
    const auto bpmOpt = position.hasValue() ? position->getBpm() : juce::Optional<double> {};
    if (! position.hasValue() || ! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
    {
        // No usable host position: stay silent rather than guess. Control
        // keeps holding whatever it outputs, with no switch.
        if (signal == Signal::Control)
            renderControl (numSamples, nullptr, 0);
        else
            buffer.clear();
        return;
    }

    const bool isPlayingNow = position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, numSamples);
    changeReporter.beginBlock (currentActiveInput);   // automation record

    const bool scheduleChanged = schedules.acquireLatest();
    const auto& schedule = schedules.readBuffer();

    // The schedule changed under us (a fresh setSwitchState() call, e.g. an
    // input was removed) — re-validate that whatever's currently "active"
    // still exists in the new input set, same "pattern changed, discard
    // stale identity" contract MidiSwitchOutputProcessor::processBlock uses
    // for its own schedule change. Unlike MidiSwitch's forced-note-off path,
    // there's no meaningful crossfade "from" here (the old input may no
    // longer even be wired), so this hard-snaps rather than ramping.
    if (scheduleChanged || scheduleResetPending)
    {
        scheduleResetPending = false;

        // Any schedule change (step edit, mode change, input add/remove,
        // grid change) restarts Trigger's step pointer - see
        // MidiSwitchOutputProcessor::processBlock's own schedule-change
        // branch for the full rationale. Sequence needs no restart: its step
        // is re-derived from the song position every block.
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
        // keep whatever's active unless it no longer exists (Sequence then
        // moves to its song-position step in the block below).
        PortId desiredActive = currentActiveInput;
        if (! stillExists)
            desiredActive = schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0;
        if (schedule.mode == AudioSwitchMode::Trigger && schedule.rotationCount > 0)
            desiredActive = schedule.rotation[(size_t) 0].inputPort;

        // Arrangement panel: inside an Input or Off segment the lane decides
        // the input; see MidiSwitchOutputProcessor's identical guard.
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
        // Stop transition: Trigger's own step pointer resets to the
        // sequence's first step, mirroring MidiSwitchOutputProcessor's own
        // Stop handling — no ramp needed either way, since transport
        // silence already implies no audible cut.
        if (! isPlayingNow && wasPlayingLastBlock && schedule.mode == AudioSwitchMode::Trigger)
        {
            triggerStepIndex = 0;
            triggerArmedStepIndex = -1;   // discard any arm from before Stop

            const PortId firstStepInput = schedule.rotationCount > 0 ? schedule.rotation[0].inputPort
                                                                      : (schedule.inputPortCount > 0 ? schedule.inputPorts[0] : 0);
            if (firstStepInput != 0 && ! stoppedByUser)
                moveTo (firstStepInput);
        }

        // Sequence follows the playhead even while stopped, so a seek shows
        // (and Play starts on) the step at the new position.
        if (! isPlayingNow && schedule.mode == AudioSwitchMode::Sequence && ! sequenceLive && ! stoppedByUser)
        {
            const PortId stepInput = sequenceInputAt (schedule, *ppqOpt);
            if (stepInput != 0 && stepInput != currentActiveInput)
                moveTo (stepInput);
        }

        wasPlayingLastBlock = isPlayingNow;
        laneFollower.reset();   // arrangement panel: the next Play enters its segment from scratch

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

    // Collect this block's switch events (sample-offset ascending) before
    // rendering — at most one for the grid-crossing path (Manual/
    // Random/Trigger's own commit), possibly several extra for Sequence/
    // Random when a block spans more than one boundary.
    std::array<SwitchEvent, maxSwitchEventsPerBlock> events;
    int eventCount = 0;

    const double samplesPerBeat = (60.0 / *bpmOpt) * currentSampleRate;
    const double blockBeats = static_cast<double> (numSamples) / samplesPerBeat;
    const double gridLengthBeats = schedule.gridLengthBeats;

    // Same exact-integer grid-index crossing detection as
    // MidiSwitchOutputProcessor::processBlock — see that method's own
    // comment for the full rationale: the block's END ppq is reconstructed
    // from the playhead's absolute sample position (getTimeInSamples),
    // NOT computed as startPpq + blockBeats, because those two expressions
    // round differently in floating point and a boundary landing near a
    // block edge could otherwise be silently dropped (a Rotation step
    // overstaying a whole grid unit at certain tempos/buffer sizes). Shared
    // by every mode, Trigger included — a Trigger In Note On only arms the
    // next step, committed at the first boundary crossed below (see
    // GraphTypes.h's AudioSwitchMode comment).
    // Under a tempo map, the transport's own ppqAtSample(): see BlockPpq.h.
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
    // Same contract as MidiSwitchOutputProcessor::processBlock's lane pass:
    // every segment entered becomes a switch event at its own offset (port
    // 0 = Off, a fade to silence), Auto restarts the scheduler, and the Mode
    // logic below only runs when the block ends in an Auto segment, from
    // that segment's start on. With no lane this whole pass emits nothing.
    const bool laneChanged = arrangementLane.acquireLatest();
    const auto& lane = arrangementLane.latest();
    const bool wasFollowingLane = laneFollower.isFollowing();
    std::array<ArrangementLaneFollower::Entry, ArrangementLaneFollower::maxEntriesPerBlock> laneEntries;
    const int laneEntryCount = laneFollower.process (lane, laneChanged, blockStartPpq, blockEndPpq,
                                                     samplesPerBeat, numSamples, jumped, laneEntries);
    int autoStartOffset = 0;

    // Tracks the input in effect after each queued event, since the rails
    // themselves only move when the render loop reaches the event.
    PortId runningAfterLane = currentActiveInput;

    auto inputExists = [&schedule] (PortId port)
    {
        for (int i = 0; i < schedule.inputPortCount; ++i)
            if (schedule.inputPorts[(size_t) i] == port)
                return true;
        return false;
    };

    // DESIGN NOTE: the first block after Play snaps to the segment's input
    // (or to silence) instead of crossfading, same as the existing
    // resume-after-Stop snap: nothing was audible a moment ago, and a fade
    // from the Stop path's step-0 input would leak 8ms of the wrong input.
    // Control was live through Stop, so it glides like any other switch.
    auto queueLaneSwitch = [&] (int offset, PortId port)
    {
        if (justStartedPlaying && offset == 0 && signal == Signal::Audio)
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
            // Exactly the Stop path's scheduler reset, then Trigger's step 0
            // input, Sequence's step at the segment start, or the current
            // input for Manual/Random (the one before Off when coming out of
            // Off, see MidiSwitch's DESIGN NOTE).
            stoppedByUser = false;   // the lane takes over from a Stop pick
            sequenceLive = false;    // and from live mode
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

    // A lane that stops following while Off brings back the input from
    // before Off, see MidiSwitchOutputProcessor's identical DESIGN NOTE.
    if (wasFollowingLane && ! laneFollower.isFollowing() && runningAfterLane == 0 && schedule.inputPortCount > 0
        && ! stoppedByUser)
        queueLaneSwitch (0, inputExists (lastNonOffInput) ? lastNonOffInput : schedule.inputPorts[0]);

    const bool modeLogicRuns = ! laneFollower.isHoldingInputOrOff();
    const double modeStartPpq = blockStartPpq + static_cast<double> (autoStartOffset) / samplesPerBeat;

    // A whole-bar grid counts real bars through the meter map (BlockPpq.h).
    const auto crossing = findGridCrossing (playHead, modeStartPpq, blockEndPpq, gridLengthBeats);
    const bool crossed = modeLogicRuns && crossing.crossed;

    if (! modeLogicRuns)
    {
        // Inside an Input or Off segment: no Mode logic, Trigger In note-ons
        // ignored, a manual queue stays pending.
        midi.clear();
        pendingInput.store (manualQueue.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    else if (schedule.mode == AudioSwitchMode::Trigger)
    {
        // Manual override still works as a one-off and still lands
        // immediately at sample 0 rather than waiting for a grid boundary -
        // unlike the Trigger In note handling below, this path is unchanged.
        // (Arrangement panel: at the Auto segment's own start when one began
        // inside this block.)
        const auto queuedManual = manualQueue.exchange (0, std::memory_order_acq_rel);
        if (queuedManual == switchStopPortId)
        {
            // Stop pick lands as immediately as an input pick in this mode.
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

        // A Trigger In Note On now ARMS the next rotation step instead of
        // switching immediately - reported bug: triggering ignored the grid
        // entirely. Committed at the first grid boundary crossed in this
        // block, exactly like Manual mode's own click-to-queue - mirrors
        // MidiSwitchOutputProcessor's own Trigger branch exactly, reading
        // Trigger In events straight off this block's own `midi` argument
        // (no dedicated capture processor needed — see this file's own class
        // comment for why). Several Note Ons before the boundary compound
        // (each arms one further step past whatever's already armed).
        for (const auto metadata : midi)
        {
            const auto msg = metadata.getMessage();
            if (! msg.isNoteOn() || schedule.rotationCount <= 0 || stoppedByUser)
                continue;   // a stopped node ignores Trigger In until an input is picked

            const int fromIndex = triggerArmedStepIndex >= 0 ? triggerArmedStepIndex : triggerStepIndex;
            triggerArmedStepIndex = (fromIndex + 1) % schedule.rotationCount;
        }

        // Consume the block's Trigger In events so a stale MIDI buffer (if the
        // graph ever reuses it without clearing, or a source double-emits) can't
        // replay a Note On into a second advance — this node producesMidi()==
        // false, so its input buffer is never read downstream and clearing it
        // here is harmless.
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

        // Surfaces the armed-but-not-yet-committed step to the UI the same
        // way a manual queue already does - falls back to any genuine manual
        // queue still in flight.
        pendingInput.store (triggerArmedStepIndex >= 0
                                 ? schedule.rotation[(size_t) triggerArmedStepIndex].inputPort
                                 : manualQueue.load (std::memory_order_relaxed),
                             std::memory_order_relaxed);
    }
    else if (schedule.mode == AudioSwitchMode::Sequence)
    {
        // Sequence: the step comes from the song position (SwitchSequence.h),
        // not from counting grid crossings. While following, the block first
        // moves to the step in effect at its start (after a seek, an edit,
        // resuming from live), then switches at every step boundary inside
        // it, each at its own sample offset. A queued pick lands on the first
        // Quantize boundary instead, in order with the step boundaries.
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
        const PortId startInput = sequenceInputAt (schedule, modeStartPpq, &stepEnd);

        if (following && startInput != 0 && startInput != runningActive)
        {
            // Play start: nothing was audible, so no fade from the old input
            // (audio only, see queueLaneSwitch).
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
            const bool stepInBlock = startInput != 0 && stepEnd <= blockEndPpq;   // (start, end], like a Quantize crossing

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
            // A block can span MORE than one grid boundary when the grid is
            // shorter than a block (the 1/4-beat grid at a large buffer and a
            // fast tempo). Emit one switch event per boundary actually
            // crossed, each at its own sample offset, rather than one per
            // block - a single event per block swallowed every extra boundary
            // and left a step overstaying by a whole grid unit each time a
            // block straddled two. `runningActive` tracks the mid-block active
            // input so a step that switches away and back within one block
            // still emits both events (comparing against the stale
            // currentActiveInput would swallow the return switch). For the
            // common one-boundary-per-block case this loop runs exactly once,
            // byte-for-byte the old single-shot logic.
            const int boundariesCrossed = crossing.count;
            PortId runningActive = runningAfterLane;   // after any lane switch queued above

            for (int b = 0; b < boundariesCrossed; ++b)
            {
                const double boundaryBeat = crossing.boundaryAt (b);
                const double beatsToBoundary = boundaryBeat - blockStartPpq;
                const int boundarySampleOffset = juce::jlimit (0, numSamples - 1,
                    static_cast<int> (std::lround (beatsToBoundary * samplesPerBeat)));

                const auto queuedPeek = manualQueue.load (std::memory_order_relaxed);

                // Stopped: Mode logic stays paused, only a new pick resolves.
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

    // Single per-sample render loop: apply any switch event exactly when
    // its own sample offset is reached, then compute both rails' gain for
    // this sample and mix. Read each active rail's input samples into
    // locals BEFORE writing the output channels — channels 0/1 are both
    // "Audio In 1" and where the output is written (the buffer is sized to
    // the wider of the two buses), so a rail reading input pair 1 must
    // capture its samples before this sample's output overwrites them,
    // same aliasing hazard MixerProcessor::processBlock's own comment
    // documents.
    int nextEvent = 0;
    for (int i = 0; i < numSamples; ++i)
    {
        while (nextEvent < eventCount && events[(size_t) nextEvent].sampleOffset == i)
        {
            // Port 0 comes from an arrangement Off segment or a Stop pick.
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

            // Read the phase BEFORE advancing it for the next sample, so
            // switchActiveInput()'s continuity math (which reads
            // getCurrentValue()) and this sample's gain agree on the SAME
            // value — reading getNextValue() here would apply a one-sample
            // phase offset and reopen the discontinuity the retarget flip
            // was written to close.
            // A settled fading-in rail short-circuits to 1 in railGain: its
            // sin has converged, and recomputing it every sample was waste.
            const float gain = railGain (rails[(size_t) r]);

            outL += railL[(size_t) r] * gain;
            outR += railR[(size_t) r] * gain;

            rails[(size_t) r].phase.getNextValue();

            // A fully-faded-out rail (phase ramp finished, so
            // cos(phase*halfPi) has settled at cos(halfPi) == 0) frees
            // itself so switchActiveInput() can reuse it as a fresh
            // incoming rail next time — mirrors how a fully-settled
            // fading-in rail just stays put as the new steady state
            // (sin(phase*halfPi) settled at sin(halfPi) == 1).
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

        // Every input advances every sample, so its ramp cursor stays in
        // step whichever rails read it.
        for (int k = 0; k < maxInputs; ++k)
            frame[(size_t) k] = controlInputs[(size_t) k].getNextValue();

        // Linear glide, phase read before it advances: same continuity
        // contract as the audio loop above. No rail at all means 0.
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
