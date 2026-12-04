#include "ResamplerProcessor.h"
#include "BlockPpq.h"

#include <cmath>
#include <limits>

namespace loom
{

namespace
{
    // Same derivation as LevelTapProcessor.cpp/RecorderProcessor.cpp's own
    // decayCoeffFor/smoothingCoeffFor (a per-block multiplier reaching
    // ~0.1% of the starting value after `seconds`, independent of sample
    // rate/block size) — duplicated rather than shared since those helpers
    // are anonymous-namespace-private to their own files.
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

    // Length choice -> segment length in beats. Index 0 (Free) is 0, meaning
    // "no cutting at all" - the session then runs as one open-ended segment
    // until disarm or transport stop. Every other entry is a whole number of
    // 4/4 bars (Loom has no time-signature concept today).
    constexpr double lengthChoiceBeats[ResamplerCaptureProcessor::lengthChoiceCount]
        = { 0.0, 4.0, 8.0, 16.0, 32.0, 64.0 };
}

// =====================================================================
// ResamplerCaptureProcessor
// =====================================================================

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

    // DESIGN NOTE, the absolute sample clock survives prepareToPlay:
    // totalSamplesWritten is deliberately NOT reset here, unlike every other
    // field below. prepareToPlay re-runs on every graph topology change -
    // connect one wire mid-session and it fires - and the message thread
    // holds absolute indices from CaptureEvents it has already drained. A
    // clock that rewound to zero underneath it would silently point those at
    // completely different audio. Keeping it monotonic for the processor's
    // whole lifetime costs nothing (it is an int64) and makes an index handed
    // out at any point stay meaningful forever.
    //
    // What a topology change DOES do is end any session in flight: the graph
    // is about to be rebuilt around us, so the honest thing is to close the
    // current segment at the last sample we actually wrote and let the
    // message thread finalize it, rather than pretend the capture continued
    // across the rebuild.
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

    // The ring covers maxRecordSeconds plus the pre-roll a session start may
    // reach back into. See maxRecordSeconds' own comment in the header: this
    // is the message thread's drain deadline, not a capture-length ceiling.
    const int wantedCapacity = juce::jmax (1, (int) std::lround (((double) maxRecordSeconds + (double) preRollSeconds)
                                                                   * currentSampleRate));

    if (captureRing.getNumSamples() != wantedCapacity)
    {
        captureRing.setSize (2, wantedCapacity, false, false, true);
        captureRing.clear();
        ringCapacitySamples = wantedCapacity;

        // Everything the ring held was written at a different capacity (and
        // possibly a different sample rate), so nothing before this instant
        // is readable any more - readRange() clamps against this.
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
    // A fixed bucket count per segment is what turns the node's waveform
    // strip into a segment-length-based canvas: whatever the Length and
    // tempo, one segment is exactly waveformBucketsPerSegment buckets wide,
    // so the live capture draws across the same box and over the previous
    // segment's drawing instead of scrolling at some rate unrelated to the
    // music. Free has no length to normalise against, so it keeps the old
    // fixed ~12Hz rate and simply grows.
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

    // Same count-reset-plus-generation-bump signal RecorderProcessor's own
    // "live waveform hand-off" DESIGN NOTE establishes - the frontend
    // accumulator clears on a generation change, which is exactly the
    // "new segment draws over the old one" behaviour wanted here.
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

    // A full queue drops the event. See maxQueuedCaptureEvents' own comment:
    // at 64 slots against a 30Hz drain and a minimum one-bar segment this
    // cannot be reached by any real Length/tempo combination, and silently
    // dropping beats blocking or allocating on the audio thread.
}

void ResamplerCaptureProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    const int channelsToCapture = juce::jmin (numChannels, 2);

    inputGain.beginBlock();

    // --- Input Gain -> captureScratch (always exactly stereo) - same
    // per-sample-outer/per-channel-inner shape RecorderProcessor uses.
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

    // --- Peak/RMS meter, post-gain (what's actually being captured) ---
    // Coefficients follow this pass's own length, see RecorderProcessor.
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

    // DESIGN NOTE, the continuous ring: every block is written into the ring
    // unconditionally, whether or not a capture session is running. That one
    // decision replaces three separate mechanisms the first version of this
    // node had - a per-take record buffer, a separate 500ms pre-roll ring
    // copied into that buffer's head at the start edge, and a single-slot
    // completion hand-off gating the next capture on the message thread
    // having drained the last one.
    //
    // The pre-roll is now simply the part of the ring behind the session
    // start, so a section's preRollSeconds is a look-back allowance rather
    // than a head that had to be copied anywhere, and segment N's pre-roll is
    // literally segment N-1's tail, already sitting there. Back-to-back
    // segments need no gap, because there is no per-take buffer to hand over
    // and therefore nothing to gate: a boundary costs one small POD event,
    // and the audio never stops flowing into the ring at all.
    //
    // The message thread's job is to stay less than the ring's own capacity
    // behind - see maxRecordSeconds and readRange().
    for (int i = 0; i < numSamples; ++i)
    {
        for (int ch = 0; ch < 2; ++ch)
            captureRing.setSample (ch, ringWritePos, captureScratch.getSample (ch, i));

        if (++ringWritePos >= ringCapacitySamples)
            ringWritePos = 0;
    }

    // Released AFTER the ring writes above: readRange()'s matching acquire
    // load is what makes the message thread's copy of everything below this
    // index safe. Events are pushed further down, so a consumer that drains
    // events first and reads this second can never see an event pointing
    // past the audio it is allowed to read.
    totalSamplesWritten.store (blockStartAbs + numSamples, std::memory_order_release);

    // --- Length grid: the boundary every segment is cut at ---
    const int lengthIdx = juce::jlimit (0, lengthChoiceCount - 1, lengthChoice.load (std::memory_order_relaxed));
    const double lengthBeats = lengthChoiceBeats[lengthIdx];   // 0.0 == Free, no cutting at all

    // Boundary-crossing detection reuses MidiSwitchProcessor::processBlock's
    // exact numerically-robust technique: reconstruct both the block's start
    // and end ppq from the playhead's own absolute sample position (not
    // startPpq + blockBeats, which can round a boundary out of existence at
    // certain tempo/buffer-size combinations - see that file's own comment
    // for the full story), then compare floor(ppq / gridLength) across the
    // block to find a crossing and its exact in-block sample offset. Unlike
    // the first version of this node, which used it once to find a capture's
    // single start edge, it now fires on EVERY boundary of a running session.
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

    // DESIGN NOTE, session and segment edges: a session starts and ends on
    // the exact block edge, with no grid wait. That is the whole point of the
    // length-slicing model - the material is cut at the next Length boundary
    // regardless, so making the user's record press wait for a boundary
    // bought nothing and cost them the head of the take. The partial stretch
    // between hitting record and the first boundary becomes segment 1, and
    // every segment after it is boundary-aligned for free. The trailing
    // partial at the end of a session is kept for the same reason.
    //
    // Note that pressing Play while armed therefore starts at ppq 0, which is
    // on every grid, so the first segment of that session is a FULL one - the
    // partial-head case only arises when arming (or starting the node's Arm)
    // while the transport is already rolling.
    const bool armedNow = armed.load (std::memory_order_relaxed);
    const bool wantCapture = armedNow && transportPlaying;

    int waveformFrom = 0;   // this block's range that belongs to the CURRENT segment's waveform

    if (! sessionActive && wantCapture)
    {
        sessionActive = true;
        sessionSourceBpm = bpm;
        segmentStartAbs = blockStartAbs;
        segmentLengthBeats = lengthBeats;

        // How far back the session's own file may reach. Bounded by both the
        // pre-roll allowance and by how much audio actually exists behind us
        // (a session starting in the first half-second after prepareToPlay
        // has less than the full 500ms available).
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
        // Either the transport genuinely stopped or Arm went off. Both end
        // the session at this block's edge; nothing from a block rendered
        // while already stopped is captured.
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

    // DESIGN NOTE, arrangement panel held-state audit: the Length grid is
    // found by comparing floor(ppq / length) across ONE block, so a seek or
    // loop wrap between blocks was invisible and the running segment just
    // kept growing past its length, gluing audio from both sides of the
    // jump into one section. A jump now closes the running segment at this
    // block's first sample and opens the next one, the same cut a grid
    // boundary makes. A Free length (0) never cuts, so it is left alone.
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

    // Deliberately a SEPARATE if, not another arm of the chain above: a
    // session that starts in the same block a Length boundary falls in still
    // owes that cut. Chaining it would silently swallow the boundary and glue
    // the partial head onto the first full segment.
    if (sessionActive && crossed)
    {
        // A Length boundary inside this block: close the running segment and
        // open the next one in the same sample. The waveform accumulation
        // below is split at the same index so a boundary never smears a few
        // samples of the new segment onto the end of the old one's drawing.
        const juce::int64 boundaryAbs = blockStartAbs + crossingSampleOffset;

        // Guards the degenerate case of a boundary landing exactly on a
        // session's own first sample, which would otherwise emit an empty
        // segment. Pressing Play while armed hits this every time: ppq 0 is
        // on every grid.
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
    // Arm is deliberately side-effect-free here, exactly like Recorder's
    // own armParamId - see this file's class comment and RecorderProcessor.h's
    // "Arm vs. the actual record side effect" DESIGN NOTE for why: this is
    // called generically by the project-load/undo/redo restore loop, which
    // must never itself begin capturing.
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

    // Lapped (the drain fell more than the ring's capacity behind) or not
    // written yet. Either way the caller has genuinely lost audio and says so
    // via reportDrainOverrun() rather than silently writing whatever the ring
    // happens to hold at those indices now.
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

// =====================================================================
// ResamplerPlaybackProcessor
// =====================================================================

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
    sectionPending.store (true, std::memory_order_release);   // after the publish, see the header's section-switch DESIGN NOTE
}

bool ResamplerPlaybackProcessor::claimLatestSection() noexcept
{
    // Cleared before the claim: a publish landing after this point raises
    // it again and is claimed next time. One landing between its own
    // publish and its flag store is claimed now and leaves the flag set,
    // which costs at most one needless restart of a sounding voice.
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
        // During a section switch the restart lands on the new section's
        // start once it is claimed, at the switch's own ramp rate.
        if (! switchingSection)
            rampStep = 1.0f / (float) declickSamples;

        // Retrigger: ramp the currently sounding voice out first (2ms,
        // click-free), then jump to the new start position the instant
        // that ramp completes - see the header's own "voice state machine"
        // comment for why this reuses DeclickOut rather than layering a
        // second voice or cutting straight to silence.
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

    // A new section is claimed at once while nothing sounds. With a voice
    // sounding it starts the switch instead: ramp out on the old section,
    // claim, ramp in from the new start, see the header's section-switch
    // DESIGN NOTE. A voice already stopping is not brought back, unless a
    // retrigger was waiting on that ramp.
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

    // Start Offset is measured from the snapped bar line INSIDE the
    // section (preRollSeconds is what makes that differ from the raw file
    // start) - read once per block, both for a fresh note-on trigger and
    // for the loop-wrap destination, per the design spec's "Playback"
    // section.
    //
    // Measured in SOURCE samples, not engine samples: `position` below walks
    // slot.buffer, which is whatever rate the WAV was decoded at, advancing
    // by rateRatio per output sample. Using currentSampleRate here (as this
    // did originally) silently scaled every offset by the rate mismatch the
    // moment a project was reopened on a device running at a different rate
    // than the one the section was captured at - a 48k capture reopened at
    // 44.1k started ~9% off, and the bar line the pre-roll head marks moved
    // with it.
    //
    // Everything derived from the slot sits in one refreshable view, since a
    // section switch can claim a new slot partway through the block.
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

    // DESIGN NOTE, playback is muted for the whole of a capture session:
    // this node exists to sit inside a feedback path, so a voice sounding
    // while the capture half is recording would be recording ITSELF - the
    // take would come back with the previous take layered underneath it. So
    // a Trigger arriving during a capture starts nothing, and a voice that
    // was already sounding when the capture began is declicked out on the
    // capture's own start edge rather than cut dead.
    //
    // captureActive is written by the capture processor's block and read
    // here; the two run in the same graph render in an unspecified order
    // (see ResamplerProcessor.h's "no ordering connection" note), so a
    // one-block skew either way is possible and harmless - a single block of
    // declick ramp is inaudible, and the capture's own first block is
    // pre-roll material anyway.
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
        // Same per-event sample-accurate handling SamplerProcessor::
        // processBlock uses, for the same reason - see that file's own
        // comment on why batching every event at sample 0 would double up
        // a retrigger that should have landed cleanly separated in time.
        while (midiIt != midiEnd && (*midiIt).samplePosition <= i)
        {
            const auto msg = (*midiIt).getMessage();
            if (msg.isNoteOn() && sampleLength > 0 && ! captureRunning)
                startVoice (startSample);
            else if (msg.isAllNotesOff())
                stopVoice();
            // Note-off is ignored entirely - same OneShot contract
            // SamplerProcessor's own OneShot mode has (see this class's
            // header comment).
            ++midiIt;
        }

        if (i == 0 && uiEdgePending)
        {
            startVoice (startSample);
            uiEdgePending = false;
        }

        const auto g = playGain.getNextValue();

        // Advance the declick envelope for whatever phase we're in BEFORE
        // reading this sample, so a retrigger's silent crossover sample
        // (old ramped to exactly 0, new starting at exactly 0) has already
        // landed by the time the read below happens.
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
                    // The old section is silent now: claim the new one and
                    // ramp in from its start, at the same rate it ramped out.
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
            // p0 is CLAMPED, not merely truncated: a non-looping voice that
            // reaches the end sets DeclickOut and then keeps running for the
            // whole 2ms ramp with `position` already past sampleLength, so an
            // unclamped index read that far off the end of the buffer (silent
            // in Release, a jassert in Debug) on every single one-shot. Held
            // at the final sample instead, the ramp fades real audio to zero
            // rather than whatever happened to sit after the buffer.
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
                    phase = Phase::DeclickOut;   // natural end - ramp out rather than a hard cut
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
    // sectionParamId is deliberately a no-op here - it exists on the
    // descriptor purely for display/MIDI-Learn (see this class's own
    // header comment); the real section switch (decode + setSection()) is
    // ProjectController's job, dispatched from its own setParam() wrapper,
    // not the live-processor restore path this method serves.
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
