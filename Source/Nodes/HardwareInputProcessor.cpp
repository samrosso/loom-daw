#include "HardwareInputProcessor.h"

#include <cmath>

namespace loom
{

namespace
{
    // RecorderProcessor's meter ballistics: instant-attack peak with a
    // ~300 ms decay, ~300 ms RMS smoothing. Coefficients follow each pass's
    // own length, since the engine may render sub-blocks.
    constexpr float meterReleaseSeconds = 0.3f;
    constexpr float meterRmsSmoothingSeconds = 0.3f;

    float decayCoeffFor (double sampleRate, int samplesPerBlock, float releaseSeconds)
    {
        if (sampleRate <= 0.0 || samplesPerBlock <= 0)
            return 0.0f;

        const auto blocksPerRelease = (releaseSeconds * sampleRate) / static_cast<double> (samplesPerBlock);
        return static_cast<float> (std::pow (0.001, 1.0 / juce::jmax (1.0, blocksPerRelease)));
    }
} // namespace

HardwareInputProcessor::ChannelPair HardwareInputProcessor::channelsForChoice (int choice) noexcept
{
    const int c = juce::jlimit (0, numChannelChoices - 1, choice);
    if (c < stereoChoices)
        return { c * 2, c * 2 + 1 };
    return { c - stereoChoices, c - stereoChoices };
}

HardwareInputProcessor::HardwareInputProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo()))
{
}

void HardwareInputProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;
    gain.prepare (sampleRate, samplesPerBlock);
    peakLevel.store (0.0f, std::memory_order_relaxed);
    rmsLevel.store (0.0f, std::memory_order_relaxed);
}

void HardwareInputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numSamples = buffer.getNumSamples();
    const int numChannels = juce::jmin (2, buffer.getNumChannels());
    if (numChannels <= 0 || numSamples <= 0)
        return;

    const auto pair = channelsForChoice (channelChoice.load (std::memory_order_relaxed));
    const auto& bus = HardwareInputBus::get();
    const float* sources[2] = { bus.getChannel (pair.left, numSamples), bus.getChannel (pair.right, numSamples) };
    sourcePresent.store (sources[0] != nullptr && sources[1] != nullptr, std::memory_order_relaxed);

    for (int ch = 0; ch < numChannels; ++ch)
    {
        if (sources[ch] != nullptr)
            buffer.copyFrom (ch, 0, sources[ch], numSamples);
        else
            buffer.clear (ch, 0, numSamples);
    }
    for (int ch = numChannels; ch < buffer.getNumChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    // Per sample, so a knob move or a modulation ramp never zippers.
    gain.beginBlock();
    auto* const* data = buffer.getArrayOfWritePointers();
    for (int i = 0; i < numSamples; ++i)
    {
        const float g = gain.getNextValue();
        for (int ch = 0; ch < numChannels; ++ch)
            data[ch][i] *= g;
    }

    const float decay = decayCoeffFor (currentSampleRate, numSamples, meterReleaseSeconds);
    const float smoothing = 1.0f - decayCoeffFor (currentSampleRate, numSamples, meterRmsSmoothingSeconds);

    const float peak = buffer.getMagnitude (0, numSamples);
    const float currentPeak = peakLevel.load (std::memory_order_relaxed);
    peakLevel.store (peak >= currentPeak ? peak : currentPeak * decay, std::memory_order_relaxed);

    float blockRms = 0.0f;
    for (int ch = 0; ch < numChannels; ++ch)
        blockRms = juce::jmax (blockRms, buffer.getRMSLevel (ch, 0, numSamples));
    const float currentRms = rmsLevel.load (std::memory_order_relaxed);
    rmsLevel.store (currentRms + (blockRms - currentRms) * smoothing, std::memory_order_relaxed);
}

void HardwareInputProcessor::setParamValue (uint32_t paramId, float value)
{
    if (paramId == channelParamId)
        channelChoice.store (juce::jlimit (0, numChannelChoices - 1, juce::roundToInt (value)), std::memory_order_relaxed);
    else if (paramId == gainParamId)
        gain.setTargetDecibels (value, gainRange);
}

void HardwareInputProcessor::setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
{
    if (paramId == gainParamId)
        gain.pushRampDecibels (values, numSamples, gainRange);
    else
        ParameterizedNode::setParamValueRamp (paramId, values, numSamples);
}

void HardwareInputProcessor::setParamModulated (uint32_t paramId, int mode)
{
    if (paramId == gainParamId)
        gain.setModulationMode (mode);
}

} // namespace loom
