#include "AudioLoopStretch.h"

#include <cmath>

namespace loom
{

namespace
{
    // Reads `count` samples at the project's own sample rate, linearly
    // resampled from `source` starting at `startSourceSample` (in SOURCE-
    // sample units) and advancing by `naturalRatio` (= sourceSampleRate /
    // currentSampleRate) source samples per output sample — the exact same
    // formula AudioLoopProcessor::renderWindow's own Natural/Resample path
    // uses per output sample, extracted here so both stretch engines below
    // can pull an analysis frame with it too. Out-of-range reads (before
    // the start or past the source's real length) write silence rather
    // than reading out of bounds, same defensive posture as the caller's
    // own per-sample loop.
    void extractResampledFrame (const juce::AudioBuffer<float>& source, int sourceChannelR,
                                double startSourceSample, double naturalRatio,
                                float* dstL, float* dstR, int count)
    {
        const int sourceLength = source.getNumSamples();

        for (int i = 0; i < count; ++i)
        {
            const double pos = startSourceSample + (double) i * naturalRatio;

            if (sourceLength < 2 || pos < 0.0 || pos >= (double) (sourceLength - 1))
            {
                dstL[i] = 0.0f;
                dstR[i] = 0.0f;
                continue;
            }

            const int p0 = (int) pos;
            const int p1 = juce::jmin (p0 + 1, sourceLength - 1);
            const float frac = (float) (pos - (double) p0);

            const float lS0 = source.getSample (0, p0);
            const float lS1 = source.getSample (0, p1);
            const float rS0 = source.getSample (sourceChannelR, p0);
            const float rS1 = source.getSample (sourceChannelR, p1);

            dstL[i] = lS0 + frac * (lS1 - lS0);
            dstR[i] = rS0 + frac * (rS1 - rS0);
        }
    }
}

// ============================================================================
// OlaAccumulator
// ============================================================================

void OlaAccumulator::reset()
{
    bufferL.fill (0.0f);
    bufferR.fill (0.0f);
    completeLocal = 0;
}

void OlaAccumulator::addGrain (const float* l, const float* r, int grainLen, int hopPosition)
{
    const int lastIndex = juce::jmin (grainLen, capacity - hopPosition);

    for (int i = 0; i < lastIndex; ++i)
    {
        const int idx = hopPosition + i;
        if (idx < 0)
            continue;
        bufferL[(size_t) idx] += l[i];
        bufferR[(size_t) idx] += r[i];
    }

    // Grains are added in non-decreasing hopPosition order (see this
    // class's own addGrain doc comment), so everything before this grain's
    // own start will never be touched again.
    completeLocal = juce::jmax (completeLocal, juce::jmin (hopPosition, capacity));
}

void OlaAccumulator::consume (float* outL, float* outR, int count)
{
    count = juce::jlimit (0, capacity, count);

    std::copy (bufferL.begin(), bufferL.begin() + count, outL);
    std::copy (bufferR.begin(), bufferR.begin() + count, outR);

    std::move (bufferL.begin() + count, bufferL.end(), bufferL.begin());
    std::move (bufferR.begin() + count, bufferR.end(), bufferR.begin());
    std::fill (bufferL.end() - count, bufferL.end(), 0.0f);
    std::fill (bufferR.end() - count, bufferR.end(), 0.0f);

    completeLocal = juce::jmax (0, completeLocal - count);
}

// ============================================================================
// WsolaEngine
// ============================================================================

WsolaEngine::WsolaEngine()
{
    // One-time table fill at construction (message thread — this engine
    // only ever lives inside a StretchVoice, which only ever lives inside
    // AudioLoopProcessor's own StretchVoicePool member, constructed with
    // the processor itself) — never touched again, so render()/reset() on
    // the audio thread only ever READ it.
    juce::dsp::WindowingFunction<float>::fillWindowingTables (
        windowTable.data(), (size_t) grainLength, juce::dsp::WindowingFunction<float>::hann, false);
}

void WsolaEngine::reset()
{
    accum.reset();
    idealReadCursor = 0.0;
    chosenGrainStart = 0.0;
    hasPrevGrain = false;
    expectedNextIdealNaturalSource = 0.0;
    hasPrior = false;
    nextHopLocal = 0;
}

void WsolaEngine::render (const juce::AudioBuffer<float>& source, int sourceChannelR,
                          double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                          float* outL, float* outR, int numSamples, double pitchRatio)
{
    // Continuity by inference: this engine never needs to be told "this is
    // a new clip" or "the transport just looped" explicitly. Two
    // time-adjacent render() calls for the SAME continuously-playing clip
    // always satisfy idealNaturalSourceStart(now) == idealNaturalSourceStart
    // (prev) + numSamples(prev) * naturalRatio(prev), regardless of
    // lengthRatio, because idealNaturalSourceStart is purely a relabeling of
    // the caller's own OUTPUT TIMELINE position in source-sample units (see
    // AudioLoopProcessor::renderWindow's sourceStartSample formula) — it
    // does not depend on how this engine's internal (stretched) read cursor
    // is actually advancing. So any gap beyond a couple of source samples
    // means a real discontinuity happened upstream (a loop wrap, a MIDI
    // retrigger, a One-Shot restart, or simply a window becoming inaudible
    // and skipping this clip for a while) — reset and reseek from the new
    // position rather than producing garbage by pretending nothing moved.
    if (! hasPrior || std::abs (idealNaturalSourceStart - expectedNextIdealNaturalSource) > continuityToleranceSamples)
    {
        accum.reset();
        nextHopLocal = 0;
        idealReadCursor = idealNaturalSourceStart;
        hasPrevGrain = false;
    }

    hasPrior = true;
    expectedNextIdealNaturalSource = idealNaturalSourceStart + (double) numSamples * naturalRatio;

    // Bounded by construction in ordinary use (capacity is generous versus
    // any real block size) — this guard exists purely so a pathological
    // block size can never spin the audio thread indefinitely; if it ever
    // trips, consume() below simply returns whatever finished audio exists
    // and pads the rest with silence rather than reading garbage.
    const int maxIterations = OlaAccumulator::capacity / hop + 2;
    int guard = 0;
    while (accum.completeAvailable() < numSamples && guard++ < maxIterations)
        synthesizeGrain (source, sourceChannelR, naturalRatio, lengthRatio, pitchRatio);

    accum.consume (outL, outR, numSamples);

    // consume() just shifted the accumulator's own coordinate frame down by
    // numSamples - nextHopLocal (the next grain's write position, in that
    // SAME local frame) must shift with it, or it grows unboundedly across
    // calls until it exceeds OlaAccumulator::capacity, at which point
    // addGrain's own bounds check silently stops placing new grains at all
    // (a real bug this pass's own tests caught: at 44.1kHz this would go
    // silent after well under a second of continuous playback).
    nextHopLocal = juce::jmax (0, nextHopLocal - numSamples);
}

void WsolaEngine::synthesizeGrain (const juce::AudioBuffer<float>& source, int sourceChannelR,
                                   double naturalRatio, double lengthRatio, double pitchRatio)
{
    // Grains are read pitchRatio times faster than natural, which is the
    // whole transpose. Everything measured in grain samples (search
    // radius, template position, chosen offset) scales with it; the ideal
    // cursor's advance below does not, so timing is left alone.
    const double grainReadRatio = naturalRatio * pitchRatio;

    // The search window is centered on the IDEAL position, never on where
    // the previous grain ended up - see idealReadCursor's own comment.
    const double candidateStart = idealReadCursor - (double) searchRadius * grainReadRatio;
    extractResampledFrame (source, sourceChannelR, candidateStart, grainReadRatio,
                           candidateL.data(), candidateR.data(), grainLength + 2 * searchRadius);

    // Cross-correlation search (left channel only — see this class's own
    // doc comment), the "similarity" half of Waveform Similarity
    // Overlap-Add. The template is the previous grain's natural
    // continuation: the source that grain would have played next, starting
    // one synthesis hop past where it really read. A candidate matching it
    // lines up in phase with the previous grain across their overlap.
    // Scores are normalized by the candidate's own energy so a louder
    // offset can't win on level alone. Ties keep the center (zero offset),
    // so flat or silent material never nudges at all. Skipped for the
    // first grain after a reset, which has nothing to continue.
    int bestOffset = searchRadius;

    if (hasPrevGrain)
    {
        extractResampledFrame (source, sourceChannelR, chosenGrainStart + (double) hop * grainReadRatio, grainReadRatio,
                               templateL.data(), templateR.data(), correlationWindow);

        auto scoreAt = [this] (int off)
        {
            double dot = 0.0, energy = 0.0;
            for (int i = 0; i < correlationWindow; ++i)
            {
                const double c = (double) candidateL[(size_t) (off + i)];
                dot += c * (double) templateL[(size_t) i];
                energy += c * c;
            }
            return dot / std::sqrt (energy + 1.0e-12);
        };

        double bestScore = scoreAt (searchRadius);

        for (int off = 0; off <= 2 * searchRadius; ++off)
        {
            if (off == searchRadius)
                continue;

            const double score = scoreAt (off);
            if (score > bestScore)
            {
                bestScore = score;
                bestOffset = off;
            }
        }
    }

    std::array<float, (size_t) grainLength> grainL {}, grainR {};
    for (int i = 0; i < grainLength; ++i)
    {
        grainL[(size_t) i] = candidateL[(size_t) (bestOffset + i)] * windowTable[(size_t) i];
        grainR[(size_t) i] = candidateR[(size_t) (bestOffset + i)] * windowTable[(size_t) i];
    }

    accum.addGrain (grainL.data(), grainR.data(), grainLength, nextHopLocal);

    // Remember where this grain really read, for the next template, but
    // advance the ideal cursor by the analysis hop alone. The offset never
    // accumulates, so the read position stays within searchRadius of the
    // exact stretched timeline position for the whole clip.
    chosenGrainStart = candidateStart + (double) bestOffset * grainReadRatio;
    hasPrevGrain = true;

    const double analysisHopSource = lengthRatio > 1.0e-6 ? (double) hop * naturalRatio / lengthRatio
                                                           : (double) hop * naturalRatio;
    idealReadCursor += analysisHopSource;
    nextHopLocal += hop;
}

// ============================================================================
// PhaseVocoderEngine
// ============================================================================

namespace
{
    // Shared by both channels' worth of work in synthesizeGrain below —
    // standard phase-vocoder bin processing: re-estimate each bin's true
    // instantaneous frequency from how far its phase drifted beyond what a
    // stationary sinusoid at the bin's own center frequency would predict
    // over one analysis hop, then accumulate a synthesis phase advancing at
    // THAT frequency but spaced by the (generally different) synthesis hop.
    // Magnitude passes through unmodified — only phase is re-timed, which is
    // what keeps pitch independent of the stretch ratio.
    void pvProcessChannel (const float* frame, std::array<float, (size_t) (2 * PhaseVocoderEngine::fftSize)>& scratch,
                           std::array<float, (size_t) PhaseVocoderEngine::numBins>& prevPhase,
                           std::array<float, (size_t) PhaseVocoderEngine::numBins>& synPhase,
                           const std::array<float, (size_t) PhaseVocoderEngine::fftSize>& window,
                           const juce::dsp::FFT& fft, double analysisHop, double synthesisHop, float* outGrain)
    {
        constexpr int fftSize = PhaseVocoderEngine::fftSize;
        constexpr int numBins = PhaseVocoderEngine::numBins;
        constexpr double twoPi = juce::MathConstants<double>::twoPi;

        for (int i = 0; i < fftSize; ++i)
            scratch[(size_t) i] = frame[i] * window[(size_t) i];
        std::fill (scratch.begin() + fftSize, scratch.end(), 0.0f);

        fft.performRealOnlyForwardTransform (scratch.data(), true);

        for (int bin = 0; bin < numBins; ++bin)
        {
            const float re = scratch[(size_t) (2 * bin)];
            const float im = scratch[(size_t) (2 * bin + 1)];
            const float magnitude = std::sqrt (re * re + im * im);
            const float phase = std::atan2 (im, re);

            const double omega = twoPi * (double) bin / (double) fftSize;
            double delta = (double) phase - (double) prevPhase[(size_t) bin] - omega * analysisHop;
            delta -= twoPi * std::round (delta / twoPi);   // wrap to [-pi, pi]
            const double trueFreq = omega + (analysisHop > 1.0e-6 ? delta / analysisHop : 0.0);

            prevPhase[(size_t) bin] = phase;
            synPhase[(size_t) bin] = (float) std::fmod (
                (double) synPhase[(size_t) bin] + trueFreq * synthesisHop, twoPi);

            scratch[(size_t) (2 * bin)] = magnitude * std::cos (synPhase[(size_t) bin]);
            scratch[(size_t) (2 * bin + 1)] = magnitude * std::sin (synPhase[(size_t) bin]);
        }

        fft.performRealOnlyInverseTransform (scratch.data());

        for (int i = 0; i < fftSize; ++i)
            outGrain[i] = scratch[(size_t) i] * window[(size_t) i];   // synthesis window too - Hann/Hann is COLA-exact at this class's 75% overlap
    }
}

void PhaseVocoderEngine::reset()
{
    accum.reset();
    prevPhaseL.fill (0.0f);
    prevPhaseR.fill (0.0f);
    synPhaseL.fill (0.0f);
    synPhaseR.fill (0.0f);
    sourceReadCursor = 0.0;
    expectedNextIdealNaturalSource = 0.0;
    hasPrior = false;
    nextHopLocal = 0;
}

void PhaseVocoderEngine::render (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                                 const juce::AudioBuffer<float>& source, int sourceChannelR,
                                 double idealNaturalSourceStart, double naturalRatio, double lengthRatio,
                                 float* outL, float* outR, int numSamples, double pitchRatio)
{
    // Same continuity-by-inference contract as WsolaEngine::render — see
    // that method's own comment for the full reasoning.
    if (! hasPrior || std::abs (idealNaturalSourceStart - expectedNextIdealNaturalSource) > continuityToleranceSamples)
    {
        accum.reset();
        prevPhaseL.fill (0.0f);
        prevPhaseR.fill (0.0f);
        synPhaseL.fill (0.0f);
        synPhaseR.fill (0.0f);
        nextHopLocal = 0;
        sourceReadCursor = idealNaturalSourceStart;
    }

    hasPrior = true;
    expectedNextIdealNaturalSource = idealNaturalSourceStart + (double) numSamples * naturalRatio;

    const int maxIterations = OlaAccumulator::capacity / hop + 2;
    int guard = 0;
    while (accum.completeAvailable() < numSamples && guard++ < maxIterations)
        synthesizeGrain (fft, window, source, sourceChannelR, naturalRatio, lengthRatio, pitchRatio);

    accum.consume (outL, outR, numSamples);

    // See WsolaEngine::render's own comment - nextHopLocal must shift with
    // the accumulator's own coordinate frame every time consume() shifts it,
    // or it grows unboundedly until it exceeds OlaAccumulator::capacity.
    nextHopLocal = juce::jmax (0, nextHopLocal - numSamples);
}

void PhaseVocoderEngine::synthesizeGrain (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                                          const juce::AudioBuffer<float>& source, int sourceChannelR,
                                          double naturalRatio, double lengthRatio, double pitchRatio)
{
    // Transpose = read the frame pitchRatio times faster (every partial
    // moves up by pitchRatio), then stretch by pitchRatio on top of
    // lengthRatio so the source is still consumed at the stretched rate
    // alone: haSource below works out to hop * naturalRatio / lengthRatio
    // whatever pitchRatio is.
    const double frameReadRatio = naturalRatio * pitchRatio;
    const double totalStretch = lengthRatio * pitchRatio;

    std::array<float, (size_t) fftSize> frameL {}, frameR {};
    extractResampledFrame (source, sourceChannelR, sourceReadCursor, frameReadRatio,
                           frameL.data(), frameR.data(), fftSize);

    // Two hop lengths, in two different domains: the phase math operates on
    // an already-resampled-to-project-rate frame (extractResampledFrame's
    // own naturalRatio correction already applied), so the phase-domain hop
    // must NOT include naturalRatio again — only lengthRatio, the genuine
    // time-stretch factor. Advancing the SOURCE read cursor, on the other
    // hand, needs the real source-sample distance, which does include it.
    const double haPhaseDomain = totalStretch > 1.0e-6 ? (double) hop / totalStretch : (double) hop;
    const double haSource = haPhaseDomain * frameReadRatio;

    std::array<float, (size_t) fftSize> grainL {}, grainR {};
    pvProcessChannel (frameL.data(), fftScratchL, prevPhaseL, synPhaseL, window, fft, haPhaseDomain, (double) hop, grainL.data());
    pvProcessChannel (frameR.data(), fftScratchR, prevPhaseR, synPhaseR, window, fft, haPhaseDomain, (double) hop, grainR.data());

    accum.addGrain (grainL.data(), grainR.data(), fftSize, nextHopLocal);

    sourceReadCursor += haSource;
    nextHopLocal += hop;
}

// ============================================================================
// StretchVoicePool
// ============================================================================

void StretchVoicePool::prepare()
{
    for (auto& v : voices)
    {
        v.trackIndex = -1;
        v.clipIndex = -1;
        v.sampleTag = nullptr;
        v.lastTouchedTick = 0;
        v.wsola.reset();
        v.phaseVocoder.reset();
    }
    tick = 0;
}

StretchVoice& StretchVoicePool::acquire (int trackIndex, int clipIndex, const juce::AudioBuffer<float>* sampleTag)
{
    ++tick;

    for (auto& v : voices)
    {
        if (v.trackIndex == trackIndex && v.clipIndex == clipIndex)
        {
            if (v.sampleTag != sampleTag)
            {
                // Same array position, genuinely different clip content
                // (setTracks() replaced what's there) - the old grain/phase
                // history must not leak into the new clip's audio.
                v.wsola.reset();
                v.phaseVocoder.reset();
                v.sampleTag = sampleTag;
            }
            v.lastTouchedTick = tick;
            return v;
        }
    }

    StretchVoice* victim = &voices[0];
    for (auto& v : voices)
        if (v.lastTouchedTick < victim->lastTouchedTick)
            victim = &v;

    victim->trackIndex = trackIndex;
    victim->clipIndex = clipIndex;
    victim->sampleTag = sampleTag;
    victim->lastTouchedTick = tick;
    victim->wsola.reset();
    victim->phaseVocoder.reset();
    return *victim;
}

} // namespace loom
