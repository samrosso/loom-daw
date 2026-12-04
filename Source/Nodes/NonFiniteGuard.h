#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace loom
{

// DESIGN NOTE: recursive DSP keeps NaN or Inf forever.
// Nodes check output and clear state. RT safe.
// Double sum can't overflow from float samples.
[[nodiscard]] inline bool bufferIsFinite (const juce::AudioBuffer<float>& buffer) noexcept
{
    double sum = 0.0;
    const int numSamples = buffer.getNumSamples();

    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        const float* data = buffer.getReadPointer (ch);
        for (int i = 0; i < numSamples; ++i)
            sum += (double) data[i] * (double) data[i];
    }

    return std::isfinite (sum);
}

} // namespace loom
