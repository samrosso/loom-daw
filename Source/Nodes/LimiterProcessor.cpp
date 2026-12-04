#include "LimiterProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // Same per-sample one-pole as CompressorProcessor.cpp: reaches ~0.1% of
    // the starting error after `seconds`.
    float onePoleCoeff (double sampleRate, float seconds) noexcept
    {
        if (sampleRate <= 0.0 || seconds <= 0.0f)
            return 1.0f;

        return 1.0f - static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, seconds * sampleRate)));
    }
}

LimiterProcessor::LimiterProcessor()
    : AudioProcessor (BusesProperties()
                           .withInput ("In", juce::AudioChannelSet::stereo())
                           .withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

int LimiterProcessor::lookaheadSamplesFor (float ms, double sampleRate) noexcept
{
    const auto clampedMs = juce::jlimit (0.0f, maxLookaheadMs, ms);
    return juce::jmax (0, (int) std::lround ((double) clampedMs * 0.001 * sampleRate));
}

void LimiterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    inputGain.prepare (sampleRate, samplesPerBlock);

    capacity = lookaheadSamplesFor (maxLookaheadMs, sampleRate) + 1;
    for (auto& line : delayLine)
        line.assign ((size_t) capacity, 0.0f);
    // One more than the window: a push lands before the expired front is
    // popped, so the queue briefly holds window + 1 entries.
    queueCapacity = capacity + 1;
    queueValue.assign ((size_t) queueCapacity, 1.0f);
    queueTime.assign ((size_t) queueCapacity, 0);
    boxRing.assign ((size_t) capacity, 1.0f);

    delayWritePos = 0;
    sampleCounter = 0;
    activeLookahead = -1;
    releaseEnvelope = 1.0f;
    currentGainReductionDb.store (0.0f, std::memory_order_relaxed);

    setLatencySamples (lookaheadSamplesFor (lookaheadMs.load (std::memory_order_relaxed), sampleRate));
}

void LimiterProcessor::releaseResources() {}

bool LimiterProcessor::syncLatencyToLookahead()
{
    const auto samples = lookaheadSamplesFor (lookaheadMs.load (std::memory_order_relaxed), currentSampleRate);
    if (samples == getLatencySamples())
        return false;

    setLatencySamples (samples);
    return true;
}

void LimiterProcessor::resetPipeline (float startGain) noexcept
{
    queueHead = 0;
    queueSize = 0;
    releaseEnvelope = startGain;
    std::fill (boxRing.begin(), boxRing.end(), startGain);
    boxPos = 0;
    boxSum = (double) startGain * (double) (activeLookahead + 1);
}

void LimiterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    auto block = getBusBuffer (buffer, true, 0);
    const auto numSamples = block.getNumSamples();
    const auto numChannels = juce::jmin (2, block.getNumChannels());

    if (capacity <= 0)
        return;

    const auto ceiling = juce::Decibels::decibelsToGain (ceilingDb.load (std::memory_order_relaxed));
    const auto releaseCoeff = onePoleCoeff (currentSampleRate, releaseMs.load (std::memory_order_relaxed) * 0.001f);

    const auto lookahead = juce::jmin (capacity - 1,
                                       lookaheadSamplesFor (lookaheadMs.load (std::memory_order_relaxed), currentSampleRate));
    if (lookahead != activeLookahead)
    {
        // Start the new window from the gain the old one had reached, so a
        // Lookahead change mid-limiting doesn't jump to unity for a window.
        const auto startGain = activeLookahead < 0 ? 1.0f : releaseEnvelope;
        activeLookahead = lookahead;
        resetPipeline (startGain);
    }

    const int window = activeLookahead + 1;
    float minGain = 1.0f;

    inputGain.beginBlock();

    for (int i = 0; i < numSamples; ++i)
    {
        const auto drive = inputGain.getNextValue();

        float peak = 0.0f;
        float driven[2] { 0.0f, 0.0f };
        for (int ch = 0; ch < numChannels; ++ch)
        {
            driven[ch] = block.getSample (ch, i) * drive;
            peak = juce::jmax (peak, std::abs (driven[ch]));
        }

        const auto required = peak > ceiling ? ceiling / peak : 1.0f;

        // Sliding window minimum over the last `window` samples.
        while (queueSize > 0)
        {
            const auto back = (queueHead + queueSize - 1) % queueCapacity;
            if (queueValue[(size_t) back] < required)
                break;
            --queueSize;
        }
        {
            const auto slot = (queueHead + queueSize) % queueCapacity;
            queueValue[(size_t) slot] = required;
            queueTime[(size_t) slot] = sampleCounter;
            ++queueSize;
        }
        while (queueTime[(size_t) queueHead] <= sampleCounter - window)
        {
            queueHead = (queueHead + 1) % queueCapacity;
            --queueSize;
        }
        const auto held = queueValue[(size_t) queueHead];

        // Release: follow a lower gain at once, recover toward a higher one.
        if (held < releaseEnvelope)
            releaseEnvelope = held;
        else
            releaseEnvelope += (held - releaseEnvelope) * releaseCoeff;

        // Moving average over the window smooths the attack across the
        // lookahead.
        boxSum += (double) releaseEnvelope - (double) boxRing[(size_t) boxPos];
        boxRing[(size_t) boxPos] = releaseEnvelope;
        boxPos = (boxPos + 1) % window;
        const auto gain = juce::jlimit (0.0f, 1.0f, (float) (boxSum / (double) window));
        minGain = juce::jmin (minGain, gain);

        const auto readPos = (delayWritePos - activeLookahead + capacity) % capacity;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto& line = delayLine[ch];
            line[(size_t) delayWritePos] = driven[ch];
            const auto delayed = line[(size_t) readPos];
            block.setSample (ch, i, juce::jlimit (-ceiling, ceiling, delayed * gain));
        }

        delayWritePos = (delayWritePos + 1) % capacity;
        ++sampleCounter;
    }

    // Any channels past stereo are not part of this node's port.
    for (int ch = numChannels; ch < block.getNumChannels(); ++ch)
        block.clear (ch, 0, numSamples);

    currentGainReductionDb.store (minGain < 1.0f ? -juce::Decibels::gainToDecibels (minGain, -100.0f) : 0.0f,
                                  std::memory_order_relaxed);
}

void LimiterProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case inputGainParamId: inputGain.setTargetDecibels (value, inputGainRange); break;
        case ceilingParamId:   ceilingDb.store (juce::jlimit (-24.0f, 0.0f, value)); break;
        case releaseParamId:   releaseMs.store (juce::jlimit (1.0f, 1000.0f, value)); break;
        case lookaheadParamId: lookaheadMs.store (juce::jlimit (0.0f, maxLookaheadMs, std::round (value))); break;
        default: break;
    }
}

void LimiterProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == inputGainParamId)
        inputGain.pushRampDecibels (values, numSamples, inputGainRange);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void LimiterProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == inputGainParamId)
        inputGain.setModulationMode (mode);
}

} // namespace loom
