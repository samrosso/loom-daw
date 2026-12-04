#include "StereoAnalyzer.h"

#include <cmath>

namespace loom
{

void StereoAnalyzer::prepare (double sampleRate)
{
    constexpr float timeConstantSeconds = 0.3f;
    const double rate = sampleRate > 0.0 ? sampleRate : 44100.0;
    smoothingCoeffPerSample = 1.0f - (float) std::exp (-1.0 / (timeConstantSeconds * rate));

    emaLR = emaLL = emaRR = 0.0f;
    emaMid = emaSide = 0.0f;

    correlation.store (0.0f, std::memory_order_relaxed);
    width.store (0.0f, std::memory_order_relaxed);
    for (auto& v : gonioX) v.store (0.0f, std::memory_order_relaxed);
    for (auto& v : gonioY) v.store (0.0f, std::memory_order_relaxed);
}

void StereoAnalyzer::process (const juce::AudioBuffer<float>& buffer, bool captureGoniometerPoints)
{
    const int numChannels = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const float* left = numChannels > 0 ? buffer.getReadPointer (0) : nullptr;
    const float* right = numChannels > 1 ? buffer.getReadPointer (1) : left;

    const float coeff = smoothingCoeffPerSample;

    for (int i = 0; i < numSamples; ++i)
    {
        const float l = left != nullptr ? left[i] : 0.0f;
        const float r = right != nullptr ? right[i] : l;

        emaLR += (l * r - emaLR) * coeff;
        emaLL += (l * l - emaLL) * coeff;
        emaRR += (r * r - emaRR) * coeff;

        const float mid = 0.5f * (l + r);
        const float side = 0.5f * (l - r);
        emaMid += (mid * mid - emaMid) * coeff;
        emaSide += (side * side - emaSide) * coeff;
    }

    // A NaN or Inf input sample would stick in every EMA for good. Start
    // them over instead, so the readings recover with the next clean block.
    if (! std::isfinite (emaLR + emaLL + emaRR + emaMid + emaSide))
        emaLR = emaLL = emaRR = emaMid = emaSide = 0.0f;

    // Tiny epsilon guards against a 0/0 at true silence - see this class's
    // own header comment for why width needs none (side is exactly 0 for
    // mono regardless).
    constexpr float epsilon = 1.0e-9f;
    const float denom = std::sqrt (juce::jmax (emaLL * emaRR, 0.0f)) + epsilon;
    correlation.store (juce::jlimit (-1.0f, 1.0f, emaLR / denom), std::memory_order_relaxed);
    width.store (juce::jmax (0.0f, emaSide / (emaMid + epsilon)), std::memory_order_relaxed);

    if (captureGoniometerPoints)
    {
        constexpr float rot = 0.70710678f;   // 1/sqrt(2)
        for (int p = 0; p < kMeterGoniometerPointCount; ++p)
        {
            const int idx = juce::jlimit (0, numSamples - 1,
                                           (int) (((juce::int64) p * numSamples) / kMeterGoniometerPointCount));
            const float l = left != nullptr ? left[idx] : 0.0f;
            const float r = right != nullptr ? right[idx] : l;
            gonioX[(size_t) p].store ((l - r) * rot, std::memory_order_relaxed);
            gonioY[(size_t) p].store ((l + r) * rot, std::memory_order_relaxed);
        }
    }
}

void StereoAnalyzer::copyGoniometerPoints (float* xDest, float* yDest) const noexcept
{
    for (int i = 0; i < kMeterGoniometerPointCount; ++i)
    {
        xDest[i] = gonioX[(size_t) i].load (std::memory_order_relaxed);
        yDest[i] = gonioY[(size_t) i].load (std::memory_order_relaxed);
    }
}

} // namespace loom
