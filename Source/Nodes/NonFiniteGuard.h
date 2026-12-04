#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace loom
{

// DESIGN NOTE: a recursive DSP node (feedback delay, FDN tank, IIR/SVF
// state, allpass chain) that once sees a NaN or Inf keeps circulating it
// until the next prepareToPlay, so one bad sample from upstream silenced or
// broke the node for the rest of the session. Each such node checks its
// output once per block with this and, on failure, clears its own state
// and the block. Audio thread safe: no allocation, one pass over the data.
//
// The sum of squares runs in double: no float sample can overflow it, so
// only a real NaN or Inf in the block makes it non-finite.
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
