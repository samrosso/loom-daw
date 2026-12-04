#include "TruePeakDetector.h"

#include <cmath>

namespace loom
{

namespace
{
    // Mirrors LevelTapProcessor.cpp's own decayExponentFor exactly (same
    // 0.3s release, same "std::exp of this underflows to 0 -> instant
    // decay" sampleRate<=0 guard) - see that file's own comment for the
    // wall-clock-not-block-count reasoning.
    constexpr float truePeakReleaseSeconds = 0.3f;

    float decayExponentFor (double sampleRate, float seconds)
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return -1.0e30f;

        return static_cast<float> (std::log (0.001) / (static_cast<double> (seconds) * sampleRate));
    }
}

TruePeakDetector::TruePeakDetector (int numChannelsIn)
    : numChannelsAtConstruction (juce::jmax (1, numChannelsIn))
{
}

void TruePeakDetector::prepare (double sampleRate, int maxBlockSize)
{
    preparedChannels = numChannelsAtConstruction;
    preparedBlockSize = juce::jmax (1, maxBlockSize);
    peakDecayExponent = decayExponentFor (sampleRate, truePeakReleaseSeconds);

    // 2 == factor exponent -> 2^2 == 4x oversampling. FIR (not the
    // polyphase IIR SaturationProcessor defaults to for its oversampling)
    // since a true-peak reading wants linear phase, not minimum latency -
    // see this class's own header comment.
    oversampler = std::make_unique<juce::dsp::Oversampling<float>> (
        (size_t) preparedChannels, (size_t) 2,
        juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple);
    oversampler->initProcessing ((size_t) preparedBlockSize);
    oversampler->reset();
    filterIsClear = true;

    truePeakLeft.store (0.0f, std::memory_order_relaxed);
    truePeakRight.store (0.0f, std::memory_order_relaxed);
}

void TruePeakDetector::process (const juce::AudioBuffer<float>& buffer)
{
    if (oversampler == nullptr)
        return;

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0 || numSamples > preparedBlockSize || buffer.getNumChannels() != preparedChannels)
        return;

    const float decayCoeff = std::exp (peakDecayExponent * static_cast<float> (numSamples));

    // A block of exact zeros (stopped transport, a muted or idle source)
    // skips the 4x oversampling, which is nearly all of this class's cost,
    // and only decays. Resetting the filter once on entry leaves it where
    // processing zeros would, except that the few-sample ring-out of the
    // last loud sample goes unmeasured: a possible inter-sample overshoot
    // right at a hard cut to silence. Acceptable for a display readout.
    bool silent = true;
    for (int ch = 0; ch < preparedChannels && silent; ++ch)
    {
        const auto range = juce::FloatVectorOperations::findMinAndMax (buffer.getReadPointer (ch), numSamples);
        silent = range.getStart() == 0.0f && range.getEnd() == 0.0f;
    }

    if (silent)
    {
        if (! filterIsClear)
        {
            oversampler->reset();
            filterIsClear = true;
        }

        truePeakLeft.store (truePeakLeft.load (std::memory_order_relaxed) * decayCoeff, std::memory_order_relaxed);
        truePeakRight.store (truePeakRight.load (std::memory_order_relaxed) * decayCoeff, std::memory_order_relaxed);
        lastBlockPeak = 0.0f;
        return;
    }

    filterIsClear = false;

    juce::dsp::AudioBlock<const float> inBlock (buffer);
    const auto osBlock = oversampler->processSamplesUp (inBlock);

    auto channelPeak = [&osBlock] (size_t channel) -> float
    {
        const auto range = osBlock.getSingleChannelBlock (channel).findMinAndMax();
        return juce::jmax (std::abs (range.getStart()), std::abs (range.getEnd()));
    };

    const float leftPeak = channelPeak (0);
    const float rightPeak = preparedChannels > 1 ? channelPeak (1) : leftPeak;
    lastBlockPeak = juce::jmax (leftPeak, rightPeak);

    // Same ">=, not >" hold-then-decay shape LevelTapProcessor::level uses -
    // see that file's own comment for why a sustained constant peak must
    // hold rather than flicker.
    const auto currentLeft = truePeakLeft.load (std::memory_order_relaxed);
    truePeakLeft.store (leftPeak >= currentLeft ? leftPeak : currentLeft * decayCoeff,
                         std::memory_order_relaxed);

    const auto currentRight = truePeakRight.load (std::memory_order_relaxed);
    truePeakRight.store (rightPeak >= currentRight ? rightPeak : currentRight * decayCoeff,
                          std::memory_order_relaxed);
}

} // namespace loom
