#include "AudioLoopProcessor.h"
#include "../Graph/TransportState.h"

#include <cmath>

namespace loom
{

namespace
{
    // AudioLoop editor Tier 1's fade envelope shape: a fixed-midpoint
    // quadratic Bezier, identical in shape to CurveLfoProcessor.cpp's own
    // evaluateCurve() (which drives CurveLfoPoint::curve) — same idiom,
    // reused here for a fade rather than a drawn LFO waveform. `curve == 0`
    // collapses to a straight line; a positive curve bulges the curve toward
    // y1, a negative one bulges it toward y0. The clamp matters: a large
    // |curve| can push the raw Bezier outside [0, 1], and a fade gain above
    // 1 would be a surprise, not a feature. Audio-thread safe: no
    // allocation, no locks, no pow()/Decibels:: calls — see this class's own
    // "renderWindow has no persistent per-clip state" DESIGN NOTE for why
    // this must stay a pure function of (t, y0, y1, curve) alone.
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
    : AudioProcessor (BusesProperties().withOutput ("Master", juce::AudioChannelSet::stereo(), true))
{
    addBus (false);   // one starting track, bus index 1 - see this class's own "dynamic buses" DESIGN NOTE

    // One-time table fill at construction (message thread, same reasoning
    // WsolaEngine's own ctor uses) - shared read-only by every voice's
    // PhaseVocoderEngine, see this class's own "time-stretch state" DESIGN
    // NOTE.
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

    // Track identity is array order (see GraphTypes.h's own comment on
    // AudioLoopTrackDescriptor) - shift every later track down one slot
    // rather than leaving a gap, exactly mirroring how GraphModel is
    // simultaneously renumbering NodeDescriptor::ports.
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
    // DESIGN NOTE, arrangement panel held-state audit: Loop mode follows a
    // seek or loop wrap for free (fmod of ppq, and the stretch engines
    // re-seek on a non-adjacent read). One-Shot measures elapsed beats
    // from ppqAtPlayStart, so a backward jump made that negative or a
    // forward one finished the pass early. A jump now restarts the pass
    // exactly like a fresh Play.
    const bool justStarted = isPlayingNow && (! wasPlayingLastBlock || jumped);
    wasPlayingLastBlock = isPlayingNow;

    if (! isPlayingNow)
        return 0;   // stopped: stay silent, same contract PianoRollProcessor's own stopped-transport handling establishes

    if (justStarted)
    {
        // A fresh play press always hears a One-Shot pass from its own
        // start - see this class's own header comment for why this is a
        // materially different formula from Loop's absolute-ppq one below.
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
            // The remainder of this block is silent - simply not emitting a
            // window for it is equivalent to an inaudible one, since nothing
            // downstream (processBlock's own window loop) treats "no window"
            // any differently from "an inaudible window" for rendering. The
            // playhead-fraction readout does still need to see this ending
            // reflected accurately - handled by processBlock() only trusting
            // the LAST window actually built, not assuming every sample got one.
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
            // Only the CURRENTLY held note's own release matters - a stray
            // note-off for some other pitch (e.g. one that already lost the
            // "held" slot to a later note-on) has nothing left to stop, and
            // this node has no per-pitch polyphony to release (see this
            // class's own header comment: any note-on retriggers, there is
            // no pitch identity beyond "the one note currently governing
            // playback").
            if (msg.getNoteNumber() == scanHeldNote)
            {
                scanHeldNote = -1;

                // Trigger mode ignores note-off entirely once triggered -
                // matches MidiSwitchMode::Trigger's "note-on only" contract
                // (GraphTypes.h) - so only Hold ever emits a stop breakpoint
                // here.
                if (triggerMode == TriggerMode::Hold)
                    breakpoints[(size_t) numBreakpoints++] = { offset, BreakpointKind::HoldOff };
            }
        }
        else if (msg.isAllNotesOff())
        {
            // A panic message hard-stops both Trigger and Hold, mirroring
            // SamplerProcessor.h's own panic-override comment - modeled as
            // fully un-triggering (elapsed -> -1 in the walk below) rather
            // than a separate "stopped" flag, so it persists correctly
            // across block boundaries the same way elapsedSamplesSinceTrigger
            // already does.
            scanHeldNote = -1;
            breakpoints[(size_t) numBreakpoints++] = { offset, BreakpointKind::Panic };
        }
    }

    heldNote = scanHeldNote;

    int numWindows = 0;
    int64_t elapsed = elapsedSamplesSinceTrigger;
    bool held = heldNote != -1;
    bool oneShotDone = triggerOneShotFinished;

    // Emits one or more windows covering [segStart, segStart + segLen),
    // during which none of elapsed/held/oneShotDone change (a breakpoint is
    // exactly what CAN change them, so this is only ever called on the gaps
    // between consecutive breakpoints, plus the lead-in before the first and
    // the tail after the last).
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

    // Defensive clamp: this processor's own live bus count and the
    // snapshot's trackCount are kept in lockstep by GraphModel::
    // addAudioLoopTrack/removeAudioLoopTrack (see this class's own "dynamic
    // buses" DESIGN NOTE), but a test driving setTracks() directly without
    // ever growing the live bus count (see AudioLoopProcessorTests.cpp)
    // should render its extra tracks' worth of clips into the master mix
    // and simply have nowhere to put a per-track signal, not read past the
    // buffer's actual bus count.
    const int liveTrackBuses = getBusCount (false) - 1;
    const int trackCount = juce::jmin (snapshot.trackCount, juce::jmax (0, liveTrackBuses));

    for (int t = 0; t < trackCount; ++t)
    {
        const auto& track = snapshot.tracks[(size_t) t];

        // AudioLoop editor Tier 1 §2.4: a non-audible track (resolved from
        // mute/solo on the message thread — see ResolvedTrack::audible's own
        // comment) contributes NOTHING, to either the master mixdown or its
        // own "Track N" bus — skipped wholesale, before touching either.
        if (! track.audible)
            continue;

        auto trackBus = getBusBuffer (buffer, false, t + 1);
        const int trackChannels = trackBus.getNumChannels();

        for (int c = 0; c < track.clipCount; ++c)
        {
            const auto& clip = track.clips[(size_t) c];
            // Tier 1 §2.1: `muted` extends the existing no-buffer/no-length
            // guard it sits next to — zero cost when muted.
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

            // Base (non-time-stretched) source position: where NATURAL
            // (unstretched) playback would be reading right now, regardless
            // of tempo - see this class's own header comment.
            // `sourceOffsetSeconds` is the clip's trim-in;
            // `overlapStartBeatWithinClip * (60/bpm)` is how far into the
            // clip's own playback (in real seconds, at the CURRENT tempo)
            // this window's start beat position represents. Wsola/
            // PhaseVocoder use this SAME position as their continuity anchor
            // (see AudioLoopStretch.h's WsolaEngine::render's own
            // "continuity by inference" comment) - it's a sensible seek
            // target for a fresh reset regardless of stretch mode, and their
            // own persistent sourceReadCursor is what actually accumulates
            // the stretched rate across multiple grains/blocks from there.
            const double overlapStartBeatWithinClip = overlapStart - clip.startBeat;
            // Under a tempo map (arrangement mode only) the time into the
            // clip is the real time since its start: see arrangementTempoMap.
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

            // Tier 1 §2.2/§2.3: the gain/fade envelope, a pure function of
            // TIMELINE position within the clip (never source position), so
            // it applies identically in every stretch mode - see this
            // method's own "Where the multiply lands" note at each write
            // site below. Tested once per clip per render window, before
            // either sample loop: `needsEnvelope` is false (the fast path)
            // whenever gainLinear == 1.0 and neither fade's own window
            // overlaps this render window's own span within the clip, in
            // which case both loops below run exactly as they did before
            // this pass, with no per-sample envelope evaluation at all.
            const double overlapEndBeatWithinClip = overlapEnd - clip.startBeat;
            const bool needsEnvelope = clip.gainLinear != 1.0
                || (clip.fadeInBeats > 0.0 && overlapStartBeatWithinClip < clip.fadeInBeats)
                || (clip.fadeOutBeats > 0.0 && (clip.lengthBeats - overlapEndBeatWithinClip) < clip.fadeOutBeats);
            const double beatsPerSample = 1.0 / samplesPerBeat;

            // Evaluates the combined gain/fade envelope at timeline beat `b`
            // - the sample's own position within the clip, clip.startBeat
            // treated as 0 - exactly the formula the design spec's §2.2
            // gives. Only ever called when needsEnvelope is true. A stack
            // lambda capturing by reference: no allocation, no state kept
            // across calls, consistent with this class's own "clip
            // rendering has no persistent per-clip state" DESIGN NOTE.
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

            // Time-stretch pass: Natural never computes a ratio at all
            // (today's original behavior, byte-for-byte). lengthBeats means
            // "the cut" uniformly in every mode (how much of the source,
            // starting at sourceOffsetSeconds, is selected, and how much
            // timeline width the clip occupies) and does NOT feed the
            // stretch ratio - see GraphTypes.h's AudioLoopClipDescriptor
            // comment. What drives the ratio is clip.stretchBpm ("the tempo
            // this cut natively represents") against the live project bpm:
            // effectiveStretchBpm falls back to bpm itself when stretchBpm
            // is the 0.0 unset sentinel, so an unset/matching stretchBpm
            // always yields lengthRatio == 1.0 - byte-identical bypass to
            // Natural, regardless of lengthBeats or the source file's real
            // length. This is what fixed the pre-existing bug where
            // switching a clip's algorithm silently changed its audio: the
            // old formula compared the cut's target duration against the
            // ENTIRE source buffer's natural duration instead of against
            // the cut's own natural duration, so any source file longer
            // than its cut (the common case) produced a large spurious
            // ratio the instant a non-Natural mode was selected, with no
            // BPM ever set by the user.
            const double effectiveStretchBpm = clip.stretchBpm > 0.0 ? clip.stretchBpm : bpm;
            const double lengthRatio = (clip.stretchMode != StretchMode::Natural) ? (effectiveStretchBpm / bpm) : 1.0;
            constexpr double stretchRatioBypassEpsilon = 0.005;
            const bool ratioNeedsStretch = std::abs (lengthRatio - 1.0) > stretchRatioBypassEpsilon;

            // Pitch keeps the clip's timing in every mode, so a transposed
            // clip always goes through a stretch engine: PhaseVocoder when
            // that's the clip's mode, WSOLA otherwise (Natural included).
            // Resample keeps its own varispeed character: the engine is
            // handed the pitch varispeed would give (1/lengthRatio) times
            // the knob's. An untransposed clip takes exactly the paths it
            // took before pitch existed.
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

                // In chunks of at most stretchChunkSamples: see that
                // constant's comment in the header. Each chunk starts
                // exactly where the engine's continuity check expects the
                // previous one to end, so chunking never reseeks.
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

                    // Tier 1 §2.3: the WSOLA/PhaseVocoder copy loop is one of
                    // the two write sites that need the envelope applied -
                    // here, on the copy out of stretchScratchL/R into the
                    // buses, not inside the stretch engine itself.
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

            // Natural, or Resample (varispeed - the same per-sample formula,
            // just with the source-rate ratio rescaled by lengthRatio so the
            // clip's own duration fills lengthBeats; pitch shifts with speed,
            // the "old-school sampler" tradeoff), or the Wsola/PhaseVocoder
            // bypass-at-ratio-1 case above falling through to this same path.
            const double sourceRateRatio = (clip.stretchMode == StretchMode::Resample && ratioNeedsStretch)
                                              ? naturalRatio / lengthRatio
                                              : naturalRatio;

            // Recomputed from sourceRateRatio, not reused from
            // idealNaturalSourceStart above - Resample's whole point is that
            // the source is read at a DIFFERENT rate than natural, so the
            // elapsed-beats-since-clip-start must be converted to elapsed
            // SOURCE samples via THIS rate, not the natural one. This
            // collapses back to idealNaturalSourceStart exactly whenever
            // sourceRateRatio == naturalRatio (Natural mode, or any bypass
            // case), so nothing changes for those.
            //
            // Under a tempo map a natural-rate clip reads at the real time
            // since its start (idealNaturalSourceStart, through the map).
            // beats * 60 / bpm only holds for one tempo: past a tempo point
            // it jumped the source position, and inside a ramp it jumped
            // every pass. Resample needs no map: its bpm cancels out.
            const bool resampleStretch = clip.stretchMode == StretchMode::Resample && ratioNeedsStretch;
            const double elapsedOutputSamples = overlapStartBeatWithinClip * (60.0 / bpm) * currentSampleRate;
            const double sourceStartSample = (arrangementTempoMap != nullptr && ! resampleStretch)
                                                 ? idealNaturalSourceStart
                                                 : clip.sourceOffsetSeconds * clip.sourceSampleRate
                                                       + elapsedOutputSamples * sourceRateRatio;

            for (int i = 0; i < overlapSamples; ++i)
            {
                const double sourcePos = sourceStartSample + (double) i * sourceRateRatio;

                // Clamp to the source's real duration regardless of what
                // lengthBeats/sourceOffsetSeconds claim - a resize handle
                // dragged past the source's actual length must not read out
                // of bounds, same defensive posture SamplerProcessor already
                // takes with its own buffer bounds.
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

                // Tier 1 §2.3: the Natural/Resample per-sample loop is the
                // second write site needing the envelope applied.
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
        return;   // no host position available - stay silent rather than guess, same contract PianoRollProcessor uses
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

    // Arrangement mode: one window at the song position, nothing else. A
    // seek or loop wrap needs nothing special: the next block simply starts
    // at the new ppq, and the stretch engines re-seek on a non-adjacent read.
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
