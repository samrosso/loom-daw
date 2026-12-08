#include "AudioLoopProcessor.h"
#include "../Graph/TransportState.h"

#include <cmath>

namespace loom
{

namespace
{
    // Quadratic Bezier fade, same shape as CurveLfo curves.
    // Clamped: a large curve could exceed unity gain.
    // Audio-thread safe and pure.
    static inline float fadeShape (double t, double y0, double y1, double curve) noexcept
    {
        const double control  = (y0 + y1) * 0.5 + curve;
        const double oneMinus = 1.0 - t;
        const double v = oneMinus * oneMinus * y0
                       + 2.0 * t * oneMinus * control
                       + t * t * y1;
        return (float) juce::jlimit (0.0, 1.0, v);
    }
}

AudioLoopProcessor::AudioLoopProcessor()
    : NodeProcessorBase (BusesProperties().withOutput ("Master", juce::AudioChannelSet::stereo(), true))
{
    addBus (false);   // one starting track, bus index 1

    // Message-thread table fill, shared by every voice.
    juce::dsp::WindowingFunction<float>::fillWindowingTables (
        pvWindow.data(), (size_t) PhaseVocoderEngine::fftSize, juce::dsp::WindowingFunction<float>::hann, false);
}

void AudioLoopProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    wasPlayingLastBlock = false;
    globalOneShotFinished = false;
    elapsedSamplesSinceTrigger = -1;
    heldNote = -1;
    triggerOneShotFinished = false;

    juce::ignoreUnused (samplesPerBlock);
    stretchVoicePool->prepare();
}

void AudioLoopProcessor::releaseResources() {}

void AudioLoopProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case loopModeParamId:
            loopModeValue.store (value >= 0.5f ? (uint32_t) LoopMode::OneShot : (uint32_t) LoopMode::Loop,
                                 std::memory_order_relaxed);
            break;

        case triggerModeParamId:
            triggerModeValue.store ((uint32_t) juce::jlimit (0, 2, (int) std::lround (value)),
                                    std::memory_order_relaxed);
            break;

        default: break;
    }
}

void AudioLoopProcessor::publish (const LoopSnapshot& snapshot)
{
    *lastPublished = snapshot;
    snapshots->writeBuffer() = snapshot;
    snapshots->publish();
}

void AudioLoopProcessor::setTracks (const std::vector<ResolvedTrack>& tracks, double loopLengthBeats)
{
    LoopSnapshot next;
    next.trackCount = juce::jmin ((int) tracks.size(), maxTracks);
    next.loopLengthBeats = juce::jmax (0.0625, loopLengthBeats);

    for (int t = 0; t < next.trackCount; ++t)
    {
        auto& dstTrack = next.tracks[(size_t) t];
        const auto& srcTrack = tracks[(size_t) t];
        dstTrack.clipCount = juce::jmin ((int) srcTrack.clips.size(), maxClipsPerTrack);
        dstTrack.audible = srcTrack.audible;

        for (int c = 0; c < dstTrack.clipCount; ++c)
        {
            const auto& srcClip = srcTrack.clips[(size_t) c];
            dstTrack.clips[(size_t) c] = { srcClip.sampleBuffer,
                                           srcClip.sourceSampleRate > 0.0 ? srcClip.sourceSampleRate : 44100.0,
                                           srcClip.startBeat,
                                           juce::jmax (0.0, srcClip.lengthBeats),
                                           juce::jmax (0.0, srcClip.sourceOffsetSeconds),
                                           srcClip.stretchMode,
                                           srcClip.stretchBpm,
                                           srcClip.gainLinear,
                                           srcClip.muted,
                                           juce::jmax (0.0, srcClip.fadeInBeats),
                                           srcClip.fadeInCurve,
                                           juce::jmax (0.0, srcClip.fadeOutBeats),
                                           srcClip.fadeOutCurve,
                                           juce::jlimit (0.25, 4.0, srcClip.pitchRatio) };
        }
    }

    publish (next);
}

bool AudioLoopProcessor::canAddBus (bool isInput) const
{
    return ! isInput && getBusCount (false) - 1 < maxTracks;
}

bool AudioLoopProcessor::canRemoveBus (bool isInput) const
{
    return ! isInput && getBusCount (false) > 2;   // master + at least 1 track
}

bool AudioLoopProcessor::canApplyBusCountChange (bool isInput, bool /*isAddingBuses*/, BusProperties& outNewBusProperties)
{
    if (isInput)
        return false;

    outNewBusProperties.busName = "Track";
    outNewBusProperties.defaultLayout = juce::AudioChannelSet::stereo();
    outNewBusProperties.isActivatedByDefault = true;
    return true;
}

void AudioLoopProcessor::addTrackSlot()
{
    LoopSnapshot next = *lastPublished;

    if (next.trackCount < maxTracks)
    {
        next.tracks[(size_t) next.trackCount] = TrackSnapshot {};
        ++next.trackCount;
    }

    publish (next);
}

void AudioLoopProcessor::removeTrackSlot (int trackIndex)
{
    LoopSnapshot next = *lastPublished;

    if (trackIndex < 0 || trackIndex >= next.trackCount)
        return;

    // Track identity is array order: shift later tracks down,
    // mirroring GraphModel's port renumbering.
    for (int i = trackIndex; i < next.trackCount - 1; ++i)
        next.tracks[(size_t) i] = next.tracks[(size_t) i + 1];

    next.tracks[(size_t) (next.trackCount - 1)] = TrackSnapshot {};
    --next.trackCount;

    publish (next);
}

int AudioLoopProcessor::buildGlobalWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, LoopMode loopMode,
                                            double loopLengthBeats, double ppqPosition, bool isPlayingNow,
                                            double samplesPerBeat, int numSamples, bool jumped)
{
    // DESIGN NOTE, arrangement panel held-state audit:
    // a jump restarts a One-Shot pass like Play.
    const bool justStarted = isPlayingNow && (! wasPlayingLastBlock || jumped);
    wasPlayingLastBlock = isPlayingNow;

    if (! isPlayingNow)
        return 0;   // stopped: stay silent, same contract PianoRollProcessor's own stopped-transport handling establishes

    if (justStarted)
    {
        // One-Shot passes start from Play, unlike Loop.
        ppqAtPlayStart = ppqPosition;
        globalOneShotFinished = false;
    }

    int numWindows = 0;
    const double blockBeats = (double) numSamples / samplesPerBeat;

    if (loopMode == LoopMode::Loop)
    {
        double wrappedStart = std::fmod (ppqPosition, loopLengthBeats);
        if (wrappedStart < 0.0)
            wrappedStart += loopLengthBeats;

        appendLoopWindows (windows, numWindows, 0, numSamples, wrappedStart, loopLengthBeats, samplesPerBeat);
    }
    else   // OneShot
    {
        if (globalOneShotFinished)
            return 0;

        const double elapsedAtStart = ppqPosition - ppqAtPlayStart;

        if (elapsedAtStart >= loopLengthBeats)
        {
            globalOneShotFinished = true;
            return 0;
        }

        const double remainingBeats = loopLengthBeats - elapsedAtStart;

        if (blockBeats <= remainingBeats)
        {
            windows[(size_t) numWindows++] = { 0, numSamples, true, elapsedAtStart };
        }
        else
        {
            const int audibleSamples = juce::jlimit (0, numSamples, (int) std::lround (remainingBeats * samplesPerBeat));
            windows[(size_t) numWindows++] = { 0, audibleSamples, true, elapsedAtStart };
            globalOneShotFinished = true;
            // No window here: the rest is silent.
        }
    }

    return numWindows;
}

int AudioLoopProcessor::buildTriggerWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, TriggerMode triggerMode,
                                             LoopMode loopMode, double loopLengthBeats, const juce::MidiBuffer& midi,
                                             double samplesPerBeat, double bpm, int numSamples)
{
    enum class BreakpointKind { TriggerOn, HoldOff, Panic };
    struct Breakpoint { int sampleOffset; BreakpointKind kind; };

    std::array<Breakpoint, (size_t) maxBreakpoints> breakpoints;
    int numBreakpoints = 0;
    int scanHeldNote = heldNote;

    for (const auto metadata : midi)
    {
        if (numBreakpoints >= maxBreakpoints)
            break;

        const auto msg = metadata.getMessage();
        const int offset = juce::jlimit (0, numSamples, metadata.samplePosition);

        if (msg.isNoteOn())
        {
            scanHeldNote = msg.getNoteNumber();
            breakpoints[(size_t) numBreakpoints++] = { offset, BreakpointKind::TriggerOn };
        }
        else if (msg.isNoteOff())
        {
            // Only the held note's release matters.
            if (msg.getNoteNumber() == scanHeldNote)
            {
                scanHeldNote = -1;

                // Trigger ignores note-off, so only Hold stops.
                if (triggerMode == TriggerMode::Hold)
                    breakpoints[(size_t) numBreakpoints++] = { offset, BreakpointKind::HoldOff };
            }
        }
        else if (msg.isAllNotesOff())
        {
            // Panic fully un-triggers, persisting across blocks.
            scanHeldNote = -1;
            breakpoints[(size_t) numBreakpoints++] = { offset, BreakpointKind::Panic };
        }
    }

    heldNote = scanHeldNote;

    int numWindows = 0;
    int64_t elapsed = elapsedSamplesSinceTrigger;
    bool held = heldNote != -1;
    bool oneShotDone = triggerOneShotFinished;

    // Covers a gap between breakpoints, where state holds.
    auto emitSegment = [&] (int segStart, int segLen)
    {
        if (segLen <= 0 || numWindows >= maxWindows)
            return;

        const bool audible = elapsed >= 0
                            && (triggerMode != TriggerMode::Hold || held)
                            && ! (loopMode == LoopMode::OneShot && oneShotDone);

        if (! audible)
        {
            windows[(size_t) numWindows++] = { segStart, segLen, false, 0.0 };
        }
        else
        {
            const double elapsedBeatsAtStart = (double) elapsed / currentSampleRate * bpm / 60.0;

            if (loopMode == LoopMode::Loop)
            {
                const double wrapped = std::fmod (elapsedBeatsAtStart, loopLengthBeats);
                appendLoopWindows (windows, numWindows, segStart, segLen, wrapped, loopLengthBeats, samplesPerBeat);
            }
            else   // OneShot
            {
                const double remainingBeats = loopLengthBeats - elapsedBeatsAtStart;
                const double segBeats = (double) segLen / samplesPerBeat;

                if (remainingBeats <= 0.0)
                {
                    oneShotDone = true;
                    windows[(size_t) numWindows++] = { segStart, segLen, false, 0.0 };
                }
                else if (segBeats <= remainingBeats)
                {
                    windows[(size_t) numWindows++] = { segStart, segLen, true, elapsedBeatsAtStart };
                }
                else
                {
                    const int audibleSamples = juce::jlimit (0, segLen, (int) std::lround (remainingBeats * samplesPerBeat));
                    windows[(size_t) numWindows++] = { segStart, audibleSamples, true, elapsedBeatsAtStart };
                    oneShotDone = true;
                }
            }
        }

        if (elapsed >= 0)
            elapsed += segLen;
    };

    int segmentStart = 0;

    for (int i = 0; i < numBreakpoints; ++i)
    {
        const auto& bp = breakpoints[(size_t) i];
        emitSegment (segmentStart, bp.sampleOffset - segmentStart);
        segmentStart = bp.sampleOffset;

        switch (bp.kind)
        {
            case BreakpointKind::TriggerOn: elapsed = 0; held = true; oneShotDone = false; break;
            case BreakpointKind::HoldOff:   held = false; break;
            case BreakpointKind::Panic:     elapsed = -1; held = false; break;
        }
    }

    emitSegment (segmentStart, numSamples - segmentStart);

    elapsedSamplesSinceTrigger = elapsed;
    triggerOneShotFinished = oneShotDone;

    return numWindows;
}

void AudioLoopProcessor::appendLoopWindows (std::array<RenderWindow, (size_t) maxWindows>& windows, int& numWindows,
                                            int sampleOffset, int sampleCount, double wrappedBeatStart,
                                            double loopLengthBeats, double samplesPerBeat) const
{
    int offset = sampleOffset;
    int remaining = sampleCount;
    double beat = juce::jmax (0.0, wrappedBeatStart);

    while (remaining > 0 && numWindows < maxWindows)
    {
        const double beatsToWrap = juce::jmax (0.0, loopLengthBeats - beat);
        const int samplesToWrap = juce::jlimit (1, remaining, (int) std::lround (beatsToWrap * samplesPerBeat));

        windows[(size_t) numWindows++] = { offset, samplesToWrap, true, beat };

        offset += samplesToWrap;
        remaining -= samplesToWrap;
        beat = 0.0;   // every subsequent sub-window starts right at the loop's own top
    }
}

void AudioLoopProcessor::renderWindow (juce::AudioBuffer<float>& buffer, const LoopSnapshot& snapshot,
                                       const RenderWindow& window, double bpm)
{
    const double samplesPerBeat = (60.0 / bpm) * currentSampleRate;
    const double windowBeatEnd = window.beatStart + (double) window.sampleCount / samplesPerBeat;

    auto master = getBusBuffer (buffer, false, 0);
    const int masterChannels = master.getNumChannels();

    // Defensive: tests may exceed the live bus count.
    // Extra tracks then reach the master only.
    const int liveTrackBuses = getBusCount (false) - 1;
    const int trackCount = juce::jmin (snapshot.trackCount, juce::jmax (0, liveTrackBuses));

    for (int t = 0; t < trackCount; ++t)
    {
        const auto& track = snapshot.tracks[(size_t) t];

        // Inaudible tracks contribute nothing, to either bus.
        if (! track.audible)
            continue;

        auto trackBus = getBusBuffer (buffer, false, t + 1);
        const int trackChannels = trackBus.getNumChannels();

        for (int c = 0; c < track.clipCount; ++c)
        {
            const auto& clip = track.clips[(size_t) c];
            // Muted clips cost nothing.
            if (clip.sampleBuffer == nullptr || clip.lengthBeats <= 0.0 || clip.muted)
                continue;

            const double clipEnd = clip.startBeat + clip.lengthBeats;
            const double overlapStart = juce::jmax (clip.startBeat, window.beatStart);
            const double overlapEnd = juce::jmin (clipEnd, windowBeatEnd);
            if (overlapEnd <= overlapStart)
                continue;

            const int sampleStartInWindow = juce::jlimit (0, window.sampleCount,
                (int) std::lround ((overlapStart - window.beatStart) * samplesPerBeat));
            const int sampleEndInWindow = juce::jlimit (0, window.sampleCount,
                (int) std::lround ((overlapEnd - window.beatStart) * samplesPerBeat));
            const int overlapSamples = sampleEndInWindow - sampleStartInWindow;
            if (overlapSamples <= 0)
                continue;

            // Unstretched source position, ignoring tempo.
            // Stretch engines use it as their reset target.
            const double overlapStartBeatWithinClip = overlapStart - clip.startBeat;
            // Tempo maps need real time since clip start.
            const double secondsIntoClip = arrangementTempoMap != nullptr
                ? arrangementTempoMap->secondsAtBeat (overlapStart) - arrangementTempoMap->secondsAtBeat (clip.startBeat)
                : overlapStartBeatWithinClip * (60.0 / bpm);
            const double idealNaturalSourceStart = clip.sourceOffsetSeconds * clip.sourceSampleRate
                                                  + secondsIntoClip * clip.sourceSampleRate;
            const double naturalRatio = clip.sourceSampleRate / currentSampleRate;

            const int sourceLength = clip.sampleBuffer->getNumSamples();
            if (sourceLength < 2)
                continue;

            const int sourceChannels = clip.sampleBuffer->getNumChannels();
            const int chR = juce::jmin (1, sourceChannels - 1);   // mono source -> both ears read channel 0

            // Envelope follows timeline position, not source.
            // Skipped entirely when it would be unity.
            const double overlapEndBeatWithinClip = overlapEnd - clip.startBeat;
            const bool needsEnvelope = clip.gainLinear != 1.0
                || (clip.fadeInBeats > 0.0 && overlapStartBeatWithinClip < clip.fadeInBeats)
                || (clip.fadeOutBeats > 0.0 && (clip.lengthBeats - overlapEndBeatWithinClip) < clip.fadeOutBeats);
            const double beatsPerSample = 1.0 / samplesPerBeat;

            // Gain and fade at clip beat `b`.
            auto envelopeGainAt = [&] (double b) noexcept -> float
            {
                double g = clip.gainLinear;

                if (clip.fadeInBeats > 0.0 && b < clip.fadeInBeats)
                    g *= fadeShape (b / clip.fadeInBeats, 0.0, 1.0, clip.fadeInCurve);

                const double tail = clip.lengthBeats - b;
                if (clip.fadeOutBeats > 0.0 && tail < clip.fadeOutBeats)
                    g *= fadeShape (1.0 - tail / clip.fadeOutBeats, 1.0, 0.0, clip.fadeOutCurve);

                return (float) g;
            };

            // The ratio comes from stretchBpm versus project bpm.
            // lengthBeats only selects the cut, never stretches.
            // Unset stretchBpm yields ratio 1, identical to Natural.
            const double effectiveStretchBpm = clip.stretchBpm > 0.0 ? clip.stretchBpm : bpm;
            const double lengthRatio = (clip.stretchMode != StretchMode::Natural) ? (effectiveStretchBpm / bpm) : 1.0;
            constexpr double stretchRatioBypassEpsilon = 0.005;
            const bool ratioNeedsStretch = std::abs (lengthRatio - 1.0) > stretchRatioBypassEpsilon;

            // Pitch keeps timing, so it needs a stretch engine.
            // Resample asks for varispeed pitch times the knob.
            constexpr double pitchBypassEpsilon = 1.0e-4;
            const bool pitched = std::abs (clip.pitchRatio - 1.0) > pitchBypassEpsilon;
            const bool engineStretches = (clip.stretchMode == StretchMode::Wsola || clip.stretchMode == StretchMode::PhaseVocoder)
                                         && ratioNeedsStretch;

            if (engineStretches || pitched)
            {
                const double enginePitch = (clip.stretchMode == StretchMode::Resample && ratioNeedsStretch)
                                               ? clip.pitchRatio / lengthRatio
                                               : clip.pitchRatio;
                const double engineLength = ratioNeedsStretch ? lengthRatio : 1.0;

                auto& voice = stretchVoicePool->acquire (t, c, clip.sampleBuffer);
                float* dstL = stretchScratchL.data();
                float* dstR = stretchScratchR.data();

                // Chunks start where the continuity check expects.
                for (int done = 0; done < overlapSamples;)
                {
                    const int n = juce::jmin (stretchChunkSamples, overlapSamples - done);
                    const double chunkSourceStart = idealNaturalSourceStart + (double) done * naturalRatio;

                    if (clip.stretchMode == StretchMode::PhaseVocoder)
                        voice.phaseVocoder.render (pvFft, pvWindow, *clip.sampleBuffer, chR, chunkSourceStart,
                                                   naturalRatio, engineLength, dstL, dstR, n, enginePitch);
                    else
                        voice.wsola.render (*clip.sampleBuffer, chR, chunkSourceStart, naturalRatio, engineLength,
                                            dstL, dstR, n, enginePitch);

                    // Envelope applies on copy out, not inside stretch.
                    for (int i = 0; i < n; ++i)
                    {
                        const int k = done + i;
                        const int outIndex = window.sampleOffset + sampleStartInWindow + k;
                        float outL = dstL[i];
                        float outR = dstR[i];

                        if (needsEnvelope)
                        {
                            const float g = envelopeGainAt (overlapStartBeatWithinClip + (double) k * beatsPerSample);
                            outL *= g;
                            outR *= g;
                        }

                        if (trackChannels > 0) trackBus.addSample (0, outIndex, outL);
                        if (trackChannels > 1) trackBus.addSample (1, outIndex, outR);
                        if (masterChannels > 0) master.addSample (0, outIndex, outL);
                        if (masterChannels > 1) master.addSample (1, outIndex, outR);
                    }

                    done += n;
                }

                continue;
            }

            // Natural, Resample varispeed, or stretch bypass.
            const double sourceRateRatio = (clip.stretchMode == StretchMode::Resample && ratioNeedsStretch)
                                              ? naturalRatio / lengthRatio
                                              : naturalRatio;

            // Uses sourceRateRatio, since Resample reads faster.
            //
            // DESIGN NOTE: natural-rate clips read real elapsed time
            // under a tempo map. Beats at one bpm jump.
            // Resample needs no map: bpm cancels.
            const bool resampleStretch = clip.stretchMode == StretchMode::Resample && ratioNeedsStretch;
            const double elapsedOutputSamples = overlapStartBeatWithinClip * (60.0 / bpm) * currentSampleRate;
            const double sourceStartSample = (arrangementTempoMap != nullptr && ! resampleStretch)
                                                 ? idealNaturalSourceStart
                                                 : clip.sourceOffsetSeconds * clip.sourceSampleRate
                                                       + elapsedOutputSamples * sourceRateRatio;

            for (int i = 0; i < overlapSamples; ++i)
            {
                const double sourcePos = sourceStartSample + (double) i * sourceRateRatio;

                // Clamp: a clip can exceed the source.
                if (sourcePos < 0.0 || sourcePos >= (double) (sourceLength - 1))
                    continue;

                const int p0 = (int) sourcePos;
                const int p1 = juce::jmin (p0 + 1, sourceLength - 1);
                const float frac = (float) (sourcePos - (double) p0);

                const float lS0 = clip.sampleBuffer->getSample (0, p0);
                const float lS1 = clip.sampleBuffer->getSample (0, p1);
                const float rS0 = clip.sampleBuffer->getSample (chR, p0);
                const float rS1 = clip.sampleBuffer->getSample (chR, p1);

                float l = lS0 + frac * (lS1 - lS0);
                float r = rS0 + frac * (rS1 - rS0);

                // Second envelope write site.
                if (needsEnvelope)
                {
                    const float g = envelopeGainAt (overlapStartBeatWithinClip + (double) i * beatsPerSample);
                    l *= g;
                    r *= g;
                }

                const int outIndex = window.sampleOffset + sampleStartInWindow + i;

                if (trackChannels > 0) trackBus.addSample (0, outIndex, l);
                if (trackChannels > 1) trackBus.addSample (1, outIndex, r);
                if (masterChannels > 0) master.addSample (0, outIndex, l);
                if (masterChannels > 1) master.addSample (1, outIndex, r);
            }
        }
    }
}

void AudioLoopProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();

    snapshots->acquireLatest();
    const auto& snapshot = snapshots->readBuffer();

    auto* playHead = getPlayHead();
    const auto position = playHead != nullptr ? playHead->getPosition()
                                               : juce::Optional<juce::AudioPlayHead::PositionInfo> {};
    if (! position.hasValue())
    {
        currentPlaybackFraction.store (-1.0f, std::memory_order_relaxed);
        return;   // no host position: stay silent
    }

    const auto ppqOpt = position->getPpqPosition();
    const auto bpmOpt = position->getBpm();
    if (! ppqOpt.hasValue() || ! bpmOpt.hasValue() || *bpmOpt <= 0.0 || currentSampleRate <= 0.0)
    {
        currentPlaybackFraction.store (-1.0f, std::memory_order_relaxed);
        return;
    }

    const double bpm = *bpmOpt;
    const bool isPlayingNow = position->getIsPlaying();
    const double samplesPerBeat = (60.0 / bpm) * currentSampleRate;
    const double loopLengthBeats = juce::jmax (0.0625, snapshot.loopLengthBeats);
    const int numSamples = buffer.getNumSamples();

    const auto loopMode = (LoopMode) loopModeValue.load (std::memory_order_relaxed);
    const auto triggerMode = (TriggerMode) triggerModeValue.load (std::memory_order_relaxed);

    const bool jumped = jumpDetector.update (position, numSamples);

    // Arrangement mode: one window at song position.
    // Stretch engines re-seek on non-adjacent reads.
    if (arrangementModeValue.load (std::memory_order_relaxed))
    {
        wasPlayingLastBlock = isPlayingNow;
        if (isPlayingNow)
        {
            const auto* transport = dynamic_cast<const TransportState*> (playHead);
            arrangementTempoMap = transport != nullptr && ! transport->getActiveTempoMap().hasConstantTempo()
                                      ? &transport->getActiveTempoMap() : nullptr;
            renderWindow (buffer, snapshot, { 0, numSamples, true, *ppqOpt }, bpm);
            arrangementTempoMap = nullptr;
        }
        currentPlaybackFraction.store (-1.0f, std::memory_order_relaxed);
        return;
    }

    std::array<RenderWindow, (size_t) maxWindows> windows;
    const int numWindows = triggerMode == TriggerMode::Global
        ? buildGlobalWindows (windows, loopMode, loopLengthBeats, *ppqOpt, isPlayingNow, samplesPerBeat, numSamples, jumped)
        : buildTriggerWindows (windows, triggerMode, loopMode, loopLengthBeats, midi, samplesPerBeat, bpm, numSamples);

    bool endedAudible = false;
    double beatAtEnd = 0.0;

    for (int w = 0; w < numWindows; ++w)
    {
        const auto& win = windows[(size_t) w];

        if (! win.audible)
        {
            endedAudible = false;
            continue;
        }

        renderWindow (buffer, snapshot, win, bpm);
        endedAudible = true;
        beatAtEnd = win.beatStart + (double) win.sampleCount / samplesPerBeat;
    }

    currentPlaybackFraction.store (endedAudible
                                       ? (float) juce::jlimit (0.0, 0.999999, beatAtEnd / loopLengthBeats)
                                       : -1.0f,
                                   std::memory_order_relaxed);
}

} // namespace loom
