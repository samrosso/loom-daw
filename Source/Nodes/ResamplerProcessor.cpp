#include "ResamplerProcessor.h"
#include "BlockPpq.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // Same ballistics as LevelTapProcessor.cpp.
    constexpr float meterReleaseSeconds = 0.3f;
    constexpr float meterRmsSmoothingSeconds = 0.3f;
    constexpr double waveformTargetBucketsPerSecond = 12.0;

    float decayCoeffFor (double sampleRate, int samplesPerBlock, float releaseSeconds)
    {
        if (sampleRate <= 0.0 || samplesPerBlock <= 0)
            return 0.0f;

        const auto blocksPerRelease = (releaseSeconds * sampleRate) / static_cast<double> (samplesPerBlock);
        return static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, blocksPerRelease)));
    }

    float smoothingCoeffFor (double sampleRate, int samplesPerBlock, float seconds)
    {
        return 1.0f - decayCoeffFor (sampleRate, samplesPerBlock, seconds);
    }

    // Beats per segment. Index 0, Free, never cuts.
    constexpr double lengthChoiceBeats[ResamplerCaptureProcessor::lengthChoiceCount]
        = { 0.0, 4.0, 8.0, 16.0, 32.0, 64.0 };
}

// --- ResamplerCaptureProcessor -------------------------------------------

ResamplerCaptureProcessor::ResamplerCaptureProcessor (std::shared_ptr<ResamplerState> sharedState)
    : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())),
      state (std::move (sharedState))
{
}

void ResamplerCaptureProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const double newRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    currentSampleRate = newRate;
    inputGain.prepare (currentSampleRate, samplesPerBlock);
    gainRampScratch.assign ((size_t) juce::jmax (1, samplesPerBlock), 1.0f);

    // DESIGN NOTE: totalSamplesWritten never resets,
    // since drained events hold absolute indices.
    // A topology change ends the session here.
    const auto writtenSoFar = totalSamplesWritten.load (std::memory_order_acquire);

    if (sessionActive)
    {
        if (writtenSoFar > segmentStartAbs)
            pushEvent ({ CaptureEvent::Type::Segment, segmentStartAbs, writtenSoFar, 0,
                          sessionSourceBpm, segmentLengthBeats });

        pushEvent ({ CaptureEvent::Type::SessionEnd, 0, writtenSoFar, 0, sessionSourceBpm, 0.0 });
    }

    sessionActive = false;
    segmentStartAbs = writtenSoFar;
    sessionSourceBpm = 120.0;
    segmentLengthBeats = 0.0;
    capturing.store (false, std::memory_order_relaxed);
    captureLimitBeats.store (0.0, std::memory_order_relaxed);
    segmentElapsedBeats.store (0.0, std::memory_order_relaxed);

    if (state != nullptr)
        state->captureActive.store (false, std::memory_order_relaxed);

    // Ring covers the drain deadline plus pre-roll.
    const int wantedCapacity = juce::jmax (1, (int) std::lround (((double) maxRecordSeconds + (double) preRollSeconds)
                                                                   * currentSampleRate));

    if (captureRing.getNumSamples() != wantedCapacity)
    {
        captureRing.setSize (2, wantedCapacity, false, false, true);
        captureRing.clear();
        ringCapacitySamples = wantedCapacity;

        // New capacity: older audio is unreadable.
        ringValidFromAbs = writtenSoFar;
    }

    ringCapacitySamples = juce::jmax (1, captureRing.getNumSamples());
    ringWritePos = (int) (writtenSoFar % (juce::int64) ringCapacitySamples);

    captureScratch.setSize (2, juce::jmax (1, samplesPerBlock), false, false, true);
    captureScratch.clear();

    overran.store (false, std::memory_order_relaxed);

    peakDecayCoeff = decayCoeffFor (currentSampleRate, samplesPerBlock, meterReleaseSeconds);
    rmsSmoothingCoeff = smoothingCoeffFor (currentSampleRate, samplesPerBlock, meterRmsSmoothingSeconds);
    peakLevel.store (0.0f, std::memory_order_relaxed);
    rmsLevel.store (0.0f, std::memory_order_relaxed);

    beginWaveformSegment (0.0, 120.0);
}

void ResamplerCaptureProcessor::releaseResources() {}

void ResamplerCaptureProcessor::beginWaveformSegment (double lengthBeats, double bpm) noexcept
{
    // Fixed buckets per segment, so the strip is length-based.
    // Free keeps ~12Hz.
    if (lengthBeats > 0.0 && bpm > 0.0 && currentSampleRate > 0.0)
    {
        const double segmentSamples = lengthBeats * (60.0 / bpm) * currentSampleRate;
        waveformSamplesPerBucket = juce::jmax (1, (int) std::lround (segmentSamples
                                                                      / (double) waveformBucketsPerSegment));
    }
    else
    {
        waveformSamplesPerBucket = juce::jmax (1, (int) std::lround (currentSampleRate / waveformTargetBucketsPerSecond));
    }

    // Count reset and generation bump clear the UI.
    waveformBucketCount.store (0, std::memory_order_release);
    waveformGeneration.fetch_add (1, std::memory_order_release);
    waveformAccumMin = std::numeric_limits<float>::max();
    waveformAccumMax = std::numeric_limits<float>::lowest();
    waveformAccumSamples = 0;
}

void ResamplerCaptureProcessor::pushEvent (const CaptureEvent& event) noexcept
{
    const auto scope = eventFifo.write (1);

    if (scope.blockSize1 > 0)
        eventSlots[(size_t) scope.startIndex1] = event;
    else if (scope.blockSize2 > 0)
        eventSlots[(size_t) scope.startIndex2] = event;

    // A full queue drops: unreachable in practice.
}

void ResamplerCaptureProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int channelsToCapture = juce::jmin (numChannels, 2);

    inputGain.beginBlock();

    // --- Input Gain into stereo captureScratch ---
    if (channelsToCapture <= 0)
    {
        captureScratch.clear (0, numSamples);
        inputGain.skip (numSamples);
    }
    else
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = inputGain.getNextValue();
            for (int ch = 0; ch < channelsToCapture; ++ch)
                captureScratch.setSample (ch, i, buffer.getSample (ch, i) * g);
        }

        if (channelsToCapture == 1)
            captureScratch.copyFrom (1, 0, captureScratch, 0, 0, numSamples);
    }

    // --- Meter, post-gain, per pass length ---
    peakDecayCoeff = decayCoeffFor (currentSampleRate, numSamples, meterReleaseSeconds);
    rmsSmoothingCoeff = smoothingCoeffFor (currentSampleRate, numSamples, meterRmsSmoothingSeconds);
    const auto peak = captureScratch.getMagnitude (0, numSamples);
    const auto currentPeak = peakLevel.load (std::memory_order_relaxed);
    peakLevel.store (peak >= currentPeak ? peak : currentPeak * peakDecayCoeff, std::memory_order_relaxed);

    float blockRms = 0.0f;
    for (int ch = 0; ch < captureScratch.getNumChannels(); ++ch)
        blockRms = juce::jmax (blockRms, captureScratch.getRMSLevel (ch, 0, numSamples));
    const auto currentRms = rmsLevel.load (std::memory_order_relaxed);
    rmsLevel.store (currentRms + (blockRms - currentRms) * rmsSmoothingCoeff, std::memory_order_relaxed);

    // --- transport read ---
    auto* activePlayHead = getPlayHead();
    const auto position = activePlayHead != nullptr ? activePlayHead->getPosition()
                                                     : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    const bool transportPlaying = position.hasValue() && position->getIsPlaying();
    const bool jumped = jumpDetector.update (position, numSamples);
    const auto bpmOpt = position.hasValue() ? position->getBpm() : std::nullopt;
    const double bpm = (bpmOpt.hasValue() && *bpmOpt > 0.0) ? *bpmOpt : 120.0;

    const juce::int64 blockStartAbs = totalSamplesWritten.load (std::memory_order_relaxed);

    // DESIGN NOTE: every block enters the ring.
    // Pre-roll is just the audio behind a start.
    // so segments run back to back.
    // The message thread must stay within capacity.
    for (int i = 0; i < numSamples; ++i)
    {
        for (int ch = 0; ch < 2; ++ch)
            captureRing.setSample (ch, ringWritePos, captureScratch.getSample (ch, i));

        if (++ringWritePos >= ringCapacitySamples)
            ringWritePos = 0;
    }

    // Release after ring writes, pairing with readRange().
    totalSamplesWritten.store (blockStartAbs + numSamples, std::memory_order_release);

    // --- Length grid: the boundary every segment is cut at ---
    const int lengthIdx = juce::jlimit (0, lengthChoiceCount - 1, lengthChoice.load (std::memory_order_relaxed));
    const double lengthBeats = lengthChoiceBeats[lengthIdx];   // 0 is Free

    // Block ppq from sample position, never start plus length.
    // Fires on every boundary of a session.
    bool crossed = false;
    int crossingSampleOffset = 0;

    if (transportPlaying && lengthBeats > 0.0 && bpmOpt.hasValue())
    {
        const double samplesPerBeat = (60.0 / bpm) * currentSampleRate;
        const auto samplesOpt = position->getTimeInSamples();
        const auto ppqOpt = position->getPpqPosition();
        const auto mapped = tempoMapBlockPpq (activePlayHead, *position, numSamples);   // BlockPpq.h
        const double blockStartPpq = mapped ? mapped->start
            : samplesOpt.hasValue()
            ? static_cast<double> (*samplesOpt) / currentSampleRate * bpm / 60.0
            : (ppqOpt.hasValue() ? *ppqOpt : 0.0);
        const double blockEndPpq = mapped ? mapped->end
            : samplesOpt.hasValue()
            ? static_cast<double> (*samplesOpt + static_cast<juce::int64> (numSamples)) / currentSampleRate * bpm / 60.0
            : blockStartPpq + (double) numSamples / samplesPerBeat;

        const double startGrid = std::floor (blockStartPpq / lengthBeats);
        const double endGrid = std::floor (blockEndPpq / lengthBeats);
        crossed = endGrid > startGrid;

        if (crossed)
        {
            const double nextBoundaryBeat = (startGrid + 1.0) * lengthBeats;
            const double beatsToBoundary = nextBoundaryBeat - blockStartPpq;
            crossingSampleOffset = juce::jlimit (0, numSamples - 1,
                                                  static_cast<int> (std::lround (beatsToBoundary * samplesPerBeat)));
        }
    }

    // DESIGN NOTE: sessions start and end on block edges.
    // Partial first and last segments are kept.
    const bool armedNow = armed.load (std::memory_order_relaxed);
    const bool wantCapture = armedNow && transportPlaying;

    int waveformFrom = 0;   // start of the CURRENT segment's range

    if (! sessionActive && wantCapture)
    {
        sessionActive = true;
        sessionSourceBpm = bpm;
        segmentStartAbs = blockStartAbs;
        segmentLengthBeats = lengthBeats;

        // Pre-roll limited by available audio.
        const auto preRollWanted = (juce::int64) std::lround ((double) preRollSeconds * currentSampleRate);
        const auto preRollAvailable = juce::jmin (blockStartAbs - ringValidFromAbs, preRollWanted);
        const auto preRollAbs = blockStartAbs - juce::jmax<juce::int64> (0, preRollAvailable);

        pushEvent ({ CaptureEvent::Type::SessionStart, blockStartAbs, blockStartAbs, preRollAbs, bpm, lengthBeats });

        overran.store (false, std::memory_order_relaxed);
        capturing.store (true, std::memory_order_relaxed);
        captureLimitBeats.store (lengthBeats, std::memory_order_relaxed);
        segmentElapsedBeats.store (0.0, std::memory_order_relaxed);

        if (state != nullptr)
            state->captureActive.store (true, std::memory_order_relaxed);

        beginWaveformSegment (lengthBeats, bpm);
    }
    else if (sessionActive && ! wantCapture)
    {
        // Stop or disarm ends the session here.
        if (blockStartAbs > segmentStartAbs)
            pushEvent ({ CaptureEvent::Type::Segment, segmentStartAbs, blockStartAbs, 0,
                          sessionSourceBpm, segmentLengthBeats });

        pushEvent ({ CaptureEvent::Type::SessionEnd, 0, blockStartAbs, 0, sessionSourceBpm, 0.0 });

        sessionActive = false;
        capturing.store (false, std::memory_order_relaxed);
        captureLimitBeats.store (0.0, std::memory_order_relaxed);
        segmentElapsedBeats.store (0.0, std::memory_order_relaxed);

        if (state != nullptr)
            state->captureActive.store (false, std::memory_order_relaxed);
    }

    // DESIGN NOTE: jumps cut the segment.
    // else audio across a seek would glue together.
    if (sessionActive && jumped && lengthBeats > 0.0 && blockStartAbs > segmentStartAbs)
    {
        pushEvent ({ CaptureEvent::Type::Segment, segmentStartAbs, blockStartAbs, 0,
                      sessionSourceBpm, segmentLengthBeats });

        segmentStartAbs = blockStartAbs;
        segmentLengthBeats = lengthBeats;
        sessionSourceBpm = bpm;
        captureLimitBeats.store (lengthBeats, std::memory_order_relaxed);
        beginWaveformSegment (lengthBeats, bpm);
    }

    // Separate if: a starting block may owe a cut too.
    if (sessionActive && crossed)
    {
        // Cut and split waveform at the same sample.
        const juce::int64 boundaryAbs = blockStartAbs + crossingSampleOffset;

        // Avoids empty segments, as at ppq 0.
        if (boundaryAbs > segmentStartAbs)
        {
            accumulateWaveform (waveformFrom, crossingSampleOffset);

            pushEvent ({ CaptureEvent::Type::Segment, segmentStartAbs, boundaryAbs, 0,
                          sessionSourceBpm, segmentLengthBeats });

            segmentStartAbs = boundaryAbs;
            segmentLengthBeats = lengthBeats;
            sessionSourceBpm = bpm;
            captureLimitBeats.store (lengthBeats, std::memory_order_relaxed);

            beginWaveformSegment (lengthBeats, bpm);
            waveformFrom = crossingSampleOffset;
        }
    }

    if (sessionActive)
    {
        accumulateWaveform (waveformFrom, numSamples);

        const auto intoSegment = (double) juce::jmax<juce::int64> (0, (blockStartAbs + numSamples) - segmentStartAbs);
        segmentElapsedBeats.store (intoSegment / currentSampleRate * sessionSourceBpm / 60.0,
                                    std::memory_order_relaxed);
    }
}

void ResamplerCaptureProcessor::accumulateWaveform (int from, int to) noexcept
{
    for (int i = from; i < to; ++i)
    {
        const float s0 = captureScratch.getSample (0, i);
        const float s1 = captureScratch.getSample (1, i);
        waveformAccumMin = juce::jmin (waveformAccumMin, s0, s1);
        waveformAccumMax = juce::jmax (waveformAccumMax, s0, s1);

        if (++waveformAccumSamples >= waveformSamplesPerBucket)
        {
            const int count = waveformBucketCount.load (std::memory_order_relaxed);
            if (count < maxWaveformBuckets)
            {
                waveformBuckets[(size_t) count] = { waveformAccumMin, waveformAccumMax };
                waveformBucketCount.store (count + 1, std::memory_order_release);
            }
            waveformAccumMin = std::numeric_limits<float>::max();
            waveformAccumMax = std::numeric_limits<float>::lowest();
            waveformAccumSamples = 0;
        }
    }
}

void ResamplerCaptureProcessor::setParamValue (uint32_t paramId, float value)
{
    // Arm is side-effect free: restore calls this.
    if (paramId == armParamId)
        armed.store (value >= 0.5f, std::memory_order_relaxed);
    else if (paramId == inputGainParamId)
        inputGain.setTargetValue (juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, value), -100.0f));
    else if (paramId == lengthParamId)
        lengthChoice.store (juce::jlimit (0, lengthChoiceCount - 1, static_cast<int> (std::lround (value))), std::memory_order_relaxed);
}

void ResamplerCaptureProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == inputGainParamId)
    {
        const int n = juce::jmin (numSamples, (int) gainRampScratch.size());
        for (int i = 0; i < n; ++i)
            gainRampScratch[(size_t) i] = juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 24.0f, values[i]), -100.0f);
        inputGain.pushRamp (gainRampScratch.data(), n);
    }
    else
    {
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
    }
}

void ResamplerCaptureProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == inputGainParamId)
        inputGain.setModulationMode (mode);
}

double ResamplerCaptureProcessor::getElapsedCaptureBeats() const noexcept
{
    return segmentElapsedBeats.load (std::memory_order_relaxed);
}

ResamplerCaptureProcessor::WaveformDelta ResamplerCaptureProcessor::getWaveformSince (int sinceCount) const
{
    WaveformDelta result;
    result.generation = waveformGeneration.load (std::memory_order_acquire);
    const int count = waveformBucketCount.load (std::memory_order_acquire);
    result.count = count;

    const int from = juce::jlimit (0, count, sinceCount);
    result.minPeaks.reserve ((size_t) (count - from));
    result.maxPeaks.reserve ((size_t) (count - from));
    for (int i = from; i < count; ++i)
    {
        result.minPeaks.push_back (waveformBuckets[(size_t) i].minPeak);
        result.maxPeaks.push_back (waveformBuckets[(size_t) i].maxPeak);
    }
    return result;
}

std::vector<ResamplerCaptureProcessor::CaptureEvent> ResamplerCaptureProcessor::drainEvents()
{
    std::vector<CaptureEvent> result;

    const int ready = eventFifo.getNumReady();
    if (ready <= 0)
        return result;

    result.reserve ((size_t) ready);
    const auto scope = eventFifo.read (ready);

    for (int i = 0; i < scope.blockSize1; ++i)
        result.push_back (eventSlots[(size_t) (scope.startIndex1 + i)]);
    for (int i = 0; i < scope.blockSize2; ++i)
        result.push_back (eventSlots[(size_t) (scope.startIndex2 + i)]);

    return result;
}

bool ResamplerCaptureProcessor::readRange (juce::int64 fromAbs, int numSamples, juce::AudioBuffer<float>& dest) const
{
    if (numSamples <= 0)
    {
        dest.setSize (2, 0, false, false, true);
        return true;
    }

    const auto total = totalSamplesWritten.load (std::memory_order_acquire);
    const auto oldest = juce::jmax (ringValidFromAbs, total - (juce::int64) ringCapacitySamples);

    // Lapped or unwritten: caller reports the loss.
    if (fromAbs < oldest || fromAbs + (juce::int64) numSamples > total)
        return false;

    dest.setSize (2, numSamples, false, false, true);

    for (int i = 0; i < numSamples; ++i)
    {
        const int ringIndex = (int) ((fromAbs + (juce::int64) i) % (juce::int64) ringCapacitySamples);
        for (int ch = 0; ch < 2; ++ch)
            dest.setSample (ch, i, captureRing.getSample (ch, ringIndex));
    }

    return true;
}

// --- ResamplerPlaybackProcessor ------------------------------------------

ResamplerPlaybackProcessor::ResamplerPlaybackProcessor (std::shared_ptr<ResamplerState> sharedState)
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
      state (std::move (sharedState))
{
}

void ResamplerPlaybackProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    playGain.prepare (currentSampleRate, samplesPerBlock);
    gainRampScratch.assign ((size_t) juce::jmax (1, samplesPerBlock), 1.0f);
    declickSamples = juce::jmax (1, (int) std::lround (0.002 * currentSampleRate));

    phase = Phase::Idle;
    position = 0.0;
    pendingRestartPosition = 0.0;
    declickGain = 0.0f;
    pendingRestart = false;
    switchingSection = false;
    restartAfterSwitch = false;
    rampStep = 1.0f / (float) declickSamples;
    uiTriggerWasDown = false;
    currentPlaybackFraction.store (-1.0f, std::memory_order_relaxed);
}

void ResamplerPlaybackProcessor::releaseResources() {}

void ResamplerPlaybackProcessor::setSection (juce::AudioBuffer<float> buffer, double preRollSecondsIn, double sourceSampleRate)
{
    auto& slot = sections.writeBuffer();
    slot.buffer = std::move (buffer);
    slot.preRollSeconds = preRollSecondsIn;
    slot.sourceSampleRate = sourceSampleRate > 0.0 ? sourceSampleRate : 44100.0;

    sections.publish();
    sectionPending.store (true, std::memory_order_release);   // after publishing
}

bool ResamplerPlaybackProcessor::claimLatestSection() noexcept
{
    // Clear before claiming, so later publishes aren't lost.
    sectionPending.exchange (false, std::memory_order_acq_rel);
    return sections.acquireLatest();
}

void ResamplerPlaybackProcessor::triggerFromUi (bool on)
{
    uiTriggerDown.store (on, std::memory_order_relaxed);
}

void ResamplerPlaybackProcessor::startVoice (double startPositionSamples)
{
    if (phase == Phase::Idle)
    {
        position = startPositionSamples;
        phase = Phase::DeclickIn;
        declickGain = 0.0f;
        pendingRestart = false;
        rampStep = 1.0f / (float) declickSamples;
    }
    else
    {
        // A switch restarts on the new section.
        if (! switchingSection)
            rampStep = 1.0f / (float) declickSamples;

        // Retrigger: declick out, then restart.
        pendingRestart = true;
        pendingRestartPosition = startPositionSamples;
        if (phase != Phase::DeclickOut)
            phase = Phase::DeclickOut;
    }
}

void ResamplerPlaybackProcessor::stopVoice()
{
    if (phase == Phase::DeclickIn || phase == Phase::Playing)
    {
        phase = Phase::DeclickOut;
        if (! switchingSection)
            rampStep = 1.0f / (float) declickSamples;
    }
    pendingRestart = false;
    restartAfterSwitch = false;
}

void ResamplerPlaybackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    // Idle claims at once; sounding voices switch first.
    if (! switchingSection)
    {
        if (phase == Phase::Idle)
        {
            claimLatestSection();
        }
        else if (sectionPending.load (std::memory_order_acquire))
        {
            switchingSection = true;
            restartAfterSwitch = phase != Phase::DeclickOut || pendingRestart;
            pendingRestart = false;
            phase = Phase::DeclickOut;
            rampStep = 1.0f / (float) juce::jmax (1, (int) std::lround (sectionSwitchSeconds * currentSampleRate));
        }
    }

    const int numSamples = buffer.getNumSamples();
    const int outChannels = buffer.getNumChannels();
    const bool loop = loopEnabled.load (std::memory_order_relaxed);

    // Start Offset is from the snapped bar line.
    // Measured in SOURCE samples: devices may differ in rate.
    // A switch can claim a new slot mid-block.
    const SectionSlot* slot = nullptr;
    int sampleLength = 0;
    int sampleChannels = 0;
    double startSample = 0.0;
    double loopSpan = 1.0;
    double rateRatio = 1.0;

    const auto refreshView = [&]
    {
        slot = &sections.readBuffer();
        sampleLength = slot->buffer.getNumSamples();
        sampleChannels = slot->buffer.getNumChannels();
        const double sourceRate = slot->sourceSampleRate > 0.0 ? slot->sourceSampleRate : currentSampleRate;
        startSample = sampleLength > 0
            ? juce::jlimit (0.0, (double) (sampleLength - 1),
                             slot->preRollSeconds * sourceRate
                                 + (double) (startOffsetMs.load (std::memory_order_relaxed) / 1000.0f) * sourceRate)
            : 0.0;
        loopSpan = sampleLength > 0 ? juce::jmax (1.0, (double) sampleLength - startSample) : 1.0;
        rateRatio = slot->sourceSampleRate / currentSampleRate;
    };
    refreshView();

    // DESIGN NOTE: playback is muted while capturing,
    // else takes record themselves.
    // A one-block flag skew is harmless.
    const bool captureRunning = state != nullptr && state->captureActive.load (std::memory_order_relaxed);

    if (captureRunning && ! captureWasRunning && phase != Phase::Idle)
        stopVoice();

    captureWasRunning = captureRunning;

    const bool uiDown = uiTriggerDown.load (std::memory_order_relaxed);
    const bool uiRisingEdge = uiDown && ! uiTriggerWasDown;
    uiTriggerWasDown = uiDown;
    bool uiEdgePending = uiRisingEdge && sampleLength > 0 && ! captureRunning;

    playGain.beginBlock();

    auto midiIt = midi.begin();
    const auto midiEnd = midi.end();

    for (int i = 0; i < numSamples; ++i)
    {
        // Sample-accurate events, as in SamplerProcessor.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn() && sampleLength > 0 && ! captureRunning)
                startVoice (startSample);
            else if (msg.isAllNotesOff())
                stopVoice();
            // OneShot: note-off ignored.
            ++midiIt;
        }

        if (i == 0 && uiEdgePending)
        {
            startVoice (startSample);
            uiEdgePending = false;
        }

        const auto g = playGain.getNextValue();

        // Advance the envelope before reading.
        if (phase == Phase::DeclickIn)
        {
            declickGain += rampStep;
            if (declickGain >= 1.0f)
            {
                declickGain = 1.0f;
                phase = Phase::Playing;
                rampStep = 1.0f / (float) declickSamples;
            }
        }
        else if (phase == Phase::DeclickOut)
        {
            declickGain -= rampStep;
            if (declickGain <= 0.0f)
            {
                declickGain = 0.0f;
                if (switchingSection)
                {
                    // Old section silent: claim the new one.
                    const bool restart = (restartAfterSwitch || pendingRestart) && ! captureRunning;
                    switchingSection = false;
                    restartAfterSwitch = false;
                    pendingRestart = false;
                    claimLatestSection();
                    refreshView();

                    if (restart && sampleLength > 0)
                    {
                        position = startSample;
                        phase = Phase::DeclickIn;
                    }
                    else
                    {
                        phase = Phase::Idle;
                        rampStep = 1.0f / (float) declickSamples;
                    }
                }
                else if (pendingRestart)
                {
                    pendingRestart = false;
                    position = pendingRestartPosition;
                    phase = Phase::DeclickIn;
                }
                else
                {
                    phase = Phase::Idle;
                }
            }
        }

        float outL = 0.0f;
        float outR = 0.0f;

        if (sampleLength > 0 && phase != Phase::Idle)
        {
            // Clamped: declick-out runs past the end.
            const int p0 = juce::jlimit (0, sampleLength - 1, (int) position);
            const int p1 = juce::jmin (p0 + 1, sampleLength - 1);
            const float frac = juce::jlimit (0.0f, 1.0f, (float) (position - (double) p0));
            const int chR = juce::jmin (1, sampleChannels - 1);

            const float lS0 = slot->buffer.getSample (0, p0);
            const float lS1 = slot->buffer.getSample (0, p1);
            const float rS0 = slot->buffer.getSample (chR, p0);
            const float rS1 = slot->buffer.getSample (chR, p1);

            outL = (lS0 + frac * (lS1 - lS0)) * declickGain * g;
            outR = (rS0 + frac * (rS1 - rS0)) * declickGain * g;

            position += rateRatio;
            if (position >= sampleLength)
            {
                if (loop)
                    position = startSample + std::fmod (position - startSample, loopSpan);
                else
                    phase = Phase::DeclickOut;   // natural end
            }
        }

        if (outChannels > 0) buffer.setSample (0, i, outL);
        if (outChannels > 1) buffer.setSample (1, i, outR);
    }

    currentPlaybackFraction.store (sampleLength > 0 && phase != Phase::Idle
                                       ? (float) (position / (double) sampleLength)
                                       : -1.0f,
                                   std::memory_order_relaxed);
}

void ResamplerPlaybackProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == playGainParamId)
    {
        const float db = juce::jlimit (-60.0f, 12.0f, value);
        playGain.setTargetValue (db <= -60.0f ? 0.0f : juce::Decibels::decibelsToGain (db));
    }
    else if (paramId == startOffsetParamId)
    {
        startOffsetMs.store (juce::jlimit (-500.0f, 500.0f, value), std::memory_order_relaxed);
    }
    else if (paramId == loopParamId)
    {
        loopEnabled.store (value >= 0.5f, std::memory_order_relaxed);
    }
    // sectionParamId is a no-op: ProjectController switches.
}

void ResamplerPlaybackProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == playGainParamId)
    {
        const int n = juce::jmin (numSamples, (int) gainRampScratch.size());
        for (int i = 0; i < n; ++i)
        {
            const float db = juce::jlimit (-60.0f, 12.0f, values[i]);
            gainRampScratch[(size_t) i] = db <= -60.0f ? 0.0f : juce::Decibels::decibelsToGain (db);
        }
        playGain.pushRamp (gainRampScratch.data(), n);
    }
    else
    {
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
    }
}

void ResamplerPlaybackProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == playGainParamId)
        playGain.setModulationMode (mode);
}

} // namespace loom
