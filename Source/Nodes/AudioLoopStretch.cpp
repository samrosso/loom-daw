#include "AudioLoopStretch.h"

#include <cmath>

namespace loom
{

namespace
{
    // Reads `count` project-rate samples, linearly resampled from `source`.
    // Out-of-range reads write silence.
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

// ===
// OlaAccumulator
// ===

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

    // Grains arrive in order, so earlier samples are final.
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

// ===
// WsolaEngine
// ===

WsolaEngine::WsolaEngine()
{
    // Filled once at construction. Audio thread only reads.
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
    // Continuity is inferred from adjacent positions.
    // A gap means a wrap or retrigger: reseek.
    if (! hasPrior || std::abs (idealNaturalSourceStart - expectedNextIdealNaturalSource) > continuityToleranceSamples)
    {
        accum.reset();
        nextHopLocal = 0;
        idealReadCursor = idealNaturalSourceStart;
        hasPrevGrain = false;
    }

    hasPrior = true;
    expectedNextIdealNaturalSource = idealNaturalSourceStart + (double) numSamples * naturalRatio;

    // Guard against a pathological block size spinning.
    // consume() then pads with silence.
    const int maxIterations = OlaAccumulator::capacity / hop + 2;
    int guard = 0;
    while (accum.completeAvailable() < numSamples && guard++ < maxIterations)
        synthesizeGrain (source, sourceChannelR, naturalRatio, lengthRatio, pitchRatio);

    accum.consume (outL, outR, numSamples);

    // consume() shifted the frame, so shift this too.
    // Otherwise grains stop being placed.
    nextHopLocal = juce::jmax (0, nextHopLocal - numSamples);
}

void WsolaEngine::synthesizeGrain (const juce::AudioBuffer<float>& source, int sourceChannelR,
                                   double naturalRatio, double lengthRatio, double pitchRatio)
{
    // Reading grains pitchRatio faster transposes. Timing unchanged.
    const double grainReadRatio = naturalRatio * pitchRatio;

    // Centred on the IDEAL position, never the last grain.
    const double candidateStart = idealReadCursor - (double) searchRadius * grainReadRatio;
    extractResampledFrame (source, sourceChannelR, candidateStart, grainReadRatio,
                           candidateL.data(), candidateR.data(), grainLength + 2 * searchRadius);

    // Left-channel cross-correlation against the previous continuation.
    // Normalized, so loudness can't win. Ties keep zero offset.
    // Skipped after a reset.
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

    // Offsets never accumulate into the ideal cursor.
    chosenGrainStart = candidateStart + (double) bestOffset * grainReadRatio;
    hasPrevGrain = true;

    const double analysisHopSource = lengthRatio > 1.0e-6 ? (double) hop * naturalRatio / lengthRatio
                                                           : (double) hop * naturalRatio;
    idealReadCursor += analysisHopSource;
    nextHopLocal += hop;
}

// ===
// PhaseVocoderEngine
// ===

namespace
{
    // Estimate each bin's true frequency from phase drift.
    // Only phase is re-timed, keeping pitch.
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
            outGrain[i] = scratch[(size_t) i] * window[(size_t) i];   // synthesis window: Hann/Hann is COLA-exact at 75% overlap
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
    // Same continuity contract as WsolaEngine::render.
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

    // Shift with consume(), see WsolaEngine::render.
    nextHopLocal = juce::jmax (0, nextHopLocal - numSamples);
}

void PhaseVocoderEngine::synthesizeGrain (const juce::dsp::FFT& fft, const std::array<float, (size_t) fftSize>& window,
                                          const juce::AudioBuffer<float>& source, int sourceChannelR,
                                          double naturalRatio, double lengthRatio, double pitchRatio)
{
    // Read pitchRatio faster, stretch by pitchRatio too.
    // Source consumption stays unaffected.
    const double frameReadRatio = naturalRatio * pitchRatio;
    const double totalStretch = lengthRatio * pitchRatio;

    std::array<float, (size_t) fftSize> frameL {}, frameR {};
    extractResampledFrame (source, sourceChannelR, sourceReadCursor, frameReadRatio,
                           frameL.data(), frameR.data(), fftSize);

    // Phase hop excludes naturalRatio: frames are already resampled.
    // The source cursor includes it.
    const double haPhaseDomain = totalStretch > 1.0e-6 ? (double) hop / totalStretch : (double) hop;
    const double haSource = haPhaseDomain * frameReadRatio;

    std::array<float, (size_t) fftSize> grainL {}, grainR {};
    pvProcessChannel (frameL.data(), fftScratchL, prevPhaseL, synPhaseL, window, fft, haPhaseDomain, (double) hop, grainL.data());
    pvProcessChannel (frameR.data(), fftScratchR, prevPhaseR, synPhaseR, window, fft, haPhaseDomain, (double) hop, grainR.data());

    accum.addGrain (grainL.data(), grainR.data(), fftSize, nextHopLocal);

    sourceReadCursor += haSource;
    nextHopLocal += hop;
}

// ===
// StretchVoicePool
// ===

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
                // Different clip here: drop old history.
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
