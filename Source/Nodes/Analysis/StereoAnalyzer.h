#pragma once

#include "../../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    Correlation, width and goniometer points from one pass.

    Sums are ~300 ms EMAs: no ring buffer needed.
    Width is side over mid energy, exactly 0 for mono.
    These two always run: the Level footer uses them.

    Goniometer points come from this block only.
    Rotated 45 degrees, so mono draws vertically.
    Captured only while the Goniometer view is active.

    Audio thread writes atomics. Message thread reads.
*/
class StereoAnalyzer
{
public:
    // Needed: see LoudnessMeter's constructor.
    StereoAnalyzer() = default;

    // Message thread. Sets smoothing and clears sums.
    void prepare (double sampleRate);

    // Audio thread, no allocation. Points only when asked.
    void process (const juce::AudioBuffer<float>& buffer, bool captureGoniometerPoints);

    [[nodiscard]] float getCorrelation() const noexcept { return correlation.load (std::memory_order_relaxed); }
    [[nodiscard]] float getWidth() const noexcept { return width.load (std::memory_order_relaxed); }

    // Message thread. Fills kMeterGoniometerPointCount values each.
    // Stale or zero while not capturing.
    void copyGoniometerPoints (float* xDest, float* yDest) const noexcept;

private:
    float smoothingCoeffPerSample = 0.0f;   // ~300 ms, set in prepare()

    float emaLR = 0.0f, emaLL = 0.0f, emaRR = 0.0f;
    float emaMid = 0.0f, emaSide = 0.0f;

    std::atomic<float> correlation { 0.0f };
    std::atomic<float> width { 0.0f };

    std::array<std::atomic<float>, (size_t) kMeterGoniometerPointCount> gonioX {};
    std::array<std::atomic<float>, (size_t) kMeterGoniometerPointCount> gonioY {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoAnalyzer)
};

} // namespace loom
