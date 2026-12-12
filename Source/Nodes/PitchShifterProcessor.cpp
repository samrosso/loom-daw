#include "PitchShifterProcessor.h"
#include "NonFiniteGuard.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace loom
{

namespace
{
    constexpr double twoPi = juce::MathConstants<double>::twoPi;
    constexpr int dryRingMask = 2 * PitchShifterProcessor::fftSize - 1;

    // Squared periodic Hann over four hops sums to 1.5.
    constexpr float olaGain = 1.0f / 1.5f;

    double wrapPhase (double x) noexcept
    {
        return x - twoPi * std::round (x / twoPi);
    }
}

PitchShifterProcessor::PitchShifterProcessor()
    : NodeProcessorBase (BusesProperties()
                              .withInput ("In", juce::AudioChannelSet::stereo())
                              .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
    // Periodic, so squares sum to a constant.
    for (int i = 0; i < fftSize; ++i)
        window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (twoPi * (double) i / (double) fftSize));
}

int PitchShifterProcessor::latencyForMode (int m) noexcept
{
    return m == (int) Mode::HighQuality ? fftSize : 0;
}

int PitchShifterProcessor::reportedLatency() const noexcept
{
    return reserveLatency.load (std::memory_order_relaxed) ? fftSize : latencyForMode (mode.load (std::memory_order_relaxed));
}

bool PitchShifterProcessor::syncLatencyToMode (bool reserve)
{
    reserveLatency.store (reserve, std::memory_order_relaxed);
    const auto samples = reportedLatency();
    if (samples == getLatencySamples())
        return false;

    setLatencySamples (samples);
    return true;
}

void PitchShifterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    for (auto* p : { &semitones, &fineCents, &windowMs, &feedback, &mix })
        p->prepare (currentSampleRate, samplesPerBlock);

    // Plus the Hermite window.
    const auto longest = (int) std::ceil (maxWindowMs * 0.001 * currentSampleRate) + (int) minDelaySamples + 4;
    const auto size = juce::nextPowerOfTwo (longest);
    for (auto& line : lines)
        line.assign ((size_t) size, 0.0f);
    lineMask = size - 1;

    for (auto& ring : dryRing)
        ring.fill (0.0f);
    dryWrite = 0;

    resetEngines();
    activeMode = mode.load (std::memory_order_relaxed);
    activeReserve = reserveLatency.load (std::memory_order_relaxed);
    fadeRemaining = 0;
    setLatencySamples (reportedLatency());
}

void PitchShifterProcessor::releaseResources() {}

void PitchShifterProcessor::resetEngines() noexcept
{
    for (auto& line : lines)
        std::fill (line.begin(), line.end(), 0.0f);
    writeIndex = 0;
    livePhase = 0.0;

    for (auto& ch : vocoder)
    {
        ch.input.fill (0.0f);
        ch.accum.fill (0.0f);
        ch.ready.fill (0.0f);
        ch.lastPhase.fill (0.0f);
        ch.sumPhase.fill (0.0f);
    }
    hopPosition = 0;
}

float PitchShifterProcessor::readDelayed (int channel, float delaySamples) const noexcept
{
    // 4-point Hermite, as in FlangerProcessor.
    const auto& line = lines[(size_t) channel];
    const int whole = (int) delaySamples;
    const float frac = delaySamples - (float) whole;

    const auto at = [&] (int samplesAgo) { return line[(size_t) ((writeIndex - samplesAgo) & lineMask)]; };
    const float xm1 = at (whole - 1);
    const float x0 = at (whole);
    const float x1 = at (whole + 1);
    const float x2 = at (whole + 2);

    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * frac + c2) * frac + c1) * frac + x0;
}

void PitchShifterProcessor::processVocoderFrame (VocoderChannel& ch, float ratio) noexcept
{
    // Expected phase advance per hop for bin k.
    constexpr double expected = twoPi * (double) hop / (double) fftSize;

    for (int i = 0; i < fftSize; ++i)
        fftScratch[(size_t) i] = ch.input[(size_t) i] * window[(size_t) i];
    std::fill (fftScratch.begin() + fftSize, fftScratch.end(), 0.0f);

    fft.performRealOnlyForwardTransform (fftScratch.data(), true);

    // Analysis: magnitude and true frequency, in bins, per bin.
    for (int k = 0; k < numBins; ++k)
    {
        const float re = fftScratch[(size_t) (2 * k)];
        const float im = fftScratch[(size_t) (2 * k + 1)];
        const double phase = std::atan2 ((double) im, (double) re);
        const double drift = wrapPhase (phase - (double) ch.lastPhase[(size_t) k] - wrapPhase ((double) k * expected));
        ch.lastPhase[(size_t) k] = (float) phase;

        anaMag[(size_t) k] = std::sqrt (re * re + im * im);
        anaBin[(size_t) k] = (float) ((double) k + drift / expected);
    }

    // Bin k lands on round(k * ratio); loudest sets frequency.
    std::fill (synMag.begin(), synMag.end(), 0.0f);
    std::fill (synPeak.begin(), synPeak.end(), 0.0f);
    for (int k = 0; k < numBins; ++k)
        synBin[(size_t) k] = (float) k;

    for (int k = 0; k < numBins; ++k)
    {
        const auto dst = (int) std::lround ((double) k * (double) ratio);
        if (dst >= numBins)
            break;   // dst only grows with k

        synMag[(size_t) dst] += anaMag[(size_t) k];
        if (anaMag[(size_t) k] > synPeak[(size_t) dst])
        {
            synPeak[(size_t) dst] = anaMag[(size_t) k];
            synBin[(size_t) dst] = anaBin[(size_t) k] * ratio;
        }
    }

    // Synthesis: each bin's phase advances at its new frequency.
    for (int k = 0; k < numBins; ++k)
    {
        const double phase = wrapPhase ((double) ch.sumPhase[(size_t) k] + (double) synBin[(size_t) k] * expected);
        ch.sumPhase[(size_t) k] = (float) phase;
        fftScratch[(size_t) (2 * k)] = synMag[(size_t) k] * (float) std::cos (phase);
        fftScratch[(size_t) (2 * k + 1)] = synMag[(size_t) k] * (float) std::sin (phase);
    }

    fft.performRealOnlyInverseTransform (fftScratch.data());

    for (int i = 0; i < fftSize; ++i)
        ch.accum[(size_t) i] += fftScratch[(size_t) i] * window[(size_t) i] * olaGain;

    std::copy (ch.accum.begin(), ch.accum.begin() + hop, ch.ready.begin());
    std::memmove (ch.accum.data(), ch.accum.data() + hop, sizeof (float) * (size_t) (fftSize - hop));
    std::fill (ch.accum.begin() + (fftSize - hop), ch.accum.end(), 0.0f);
    std::memmove (ch.input.data(), ch.input.data() + hop, sizeof (float) * (size_t) (fftSize - hop));
}

void PitchShifterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = juce::jmin (2, buffer.getNumChannels());
    if (lineMask == 0)
        return;   // not prepared: pass through

    const int requested = mode.load (std::memory_order_relaxed);
    const bool reserve = reserveLatency.load (std::memory_order_relaxed);
    if (requested != activeMode || reserve != activeReserve)
    {
        activeMode = requested;
        activeReserve = reserve;
        resetEngines();
        fadeRemaining = modeFadeSamples;
    }
    const bool live = activeMode == (int) Mode::Live;
    // Reserved Live mode runs fftSize late, matching HQ.
    const bool liveDelayed = live && activeReserve;

    for (auto* p : { &semitones, &fineCents, &windowMs, &feedback, &mix })
        p->beginBlock();

    const float samplesPerMs = (float) (0.001 * currentSampleRate);
    const float maxDelaySamples = (float) (lineMask - 3);

    for (int i = 0; i < numSamples; ++i)
    {
        const float semi = juce::jlimit (-maxSemitones, maxSemitones, semitones.getNextValue());
        const float cents = juce::jlimit (-maxCents, maxCents, fineCents.getNextValue());
        const float ratio = std::exp2 ((semi + 0.01f * cents) / 12.0f);
        const float windowSamples = juce::jlimit (minWindowMs, maxWindowMs, windowMs.getNextValue()) * samplesPerMs;
        const float fbNow = juce::jlimit (0.0f, maxFeedback, feedback.getNextValue());
        const float mixNow = juce::jlimit (0.0f, 1.0f, mix.getNextValue());

        float fade = 1.0f;
        if (fadeRemaining > 0)
            fade = 1.0f - (float) fadeRemaining-- / (float) modeFadeSamples;

        if (live)
        {
            livePhase += (1.0 - (double) ratio) / (double) windowSamples;
            livePhase -= std::floor (livePhase);
            double phaseB = livePhase + 0.5;
            phaseB -= std::floor (phaseB);

            const float delayA = juce::jmin (maxDelaySamples, minDelaySamples + (float) livePhase * windowSamples);
            const float delayB = juce::jmin (maxDelaySamples, minDelaySamples + (float) phaseB * windowSamples);
            const float s = (float) std::sin (juce::MathConstants<double>::pi * livePhase);
            const float gainA = s * s;
            const float gainB = 1.0f - gainA;

            const int dryRead = (dryWrite - fftSize) & dryRingMask;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* samples = buffer.getWritePointer (ch);
                auto& ring = dryRing[(size_t) ch];
                ring[(size_t) dryWrite] = samples[i];
                const float dry = liveDelayed ? ring[(size_t) dryRead] : samples[i];
                const float wet = gainA * readDelayed (ch, delayA) + gainB * readDelayed (ch, delayB);

                lines[(size_t) ch][(size_t) writeIndex] = dry + fbNow * wet;
                samples[i] = fade * (dry + mixNow * (wet - dry));
            }

            writeIndex = (writeIndex + 1) & lineMask;
        }
        else
        {
            const int dryRead = (dryWrite - fftSize) & dryRingMask;
            for (int ch = 0; ch < numChannels; ++ch)
            {
                auto* samples = buffer.getWritePointer (ch);
                auto& voc = vocoder[(size_t) ch];
                const float dry = samples[i];
                const float delayedDry = dryRing[(size_t) ch][(size_t) dryRead];
                const float wet = voc.ready[(size_t) hopPosition];

                voc.input[(size_t) (fftSize - hop + hopPosition)] = dry + fbNow * wet;
                dryRing[(size_t) ch][(size_t) dryWrite] = dry;
                samples[i] = fade * (delayedDry + mixNow * (wet - delayedDry));
            }

            if (++hopPosition == hop)
            {
                for (int ch = 0; ch < numChannels; ++ch)
                    processVocoderFrame (vocoder[(size_t) ch], ratio);
                hopPosition = 0;
            }
        }

        dryWrite = (dryWrite + 1) & dryRingMask;
    }

    if (! bufferIsFinite (buffer))
    {
        resetEngines();
        for (auto& ring : dryRing)
            ring.fill (0.0f);
        buffer.clear();
    }
}

ModulatableParam* PitchShifterProcessor::findSmoothed (uint32_t paramId) noexcept
{
    switch (paramId)
    {
        case semitonesParamId: return &semitones;
        case fineParamId:      return &fineCents;
        case windowParamId:    return &windowMs;
        case feedbackParamId:  return &feedback;
        case mixParamId:       return &mix;
        default:               return nullptr;
    }
}

void PitchShifterProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case modeParamId:      mode.store (value >= 0.5f ? (int) Mode::HighQuality : (int) Mode::Live); break;
        case semitonesParamId: semitones.setTargetValue (juce::jlimit (-maxSemitones, maxSemitones, value)); break;
        case fineParamId:      fineCents.setTargetValue (juce::jlimit (-maxCents, maxCents, value)); break;
        case windowParamId:    windowMs.setTargetValue (juce::jlimit (minWindowMs, maxWindowMs, value)); break;
        case feedbackParamId:  feedback.setTargetValue (juce::jlimit (0.0f, maxFeedback, value)); break;
        case mixParamId:       mix.setTargetValue (juce::jlimit (0.0f, 1.0f, value)); break;
        default: break;
    }
}

void PitchShifterProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (auto* p = findSmoothed (paramId))
        p->pushRamp (values, numSamples);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void PitchShifterProcessor::setParamModulated (uint32_t paramId, int modulationMode)
{
    if (auto* p = findSmoothed (paramId))
        p->setModulationMode (modulationMode);
}

} // namespace loom
