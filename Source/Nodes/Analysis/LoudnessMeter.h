#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    ITU-R BS.1770-4 loudness: Momentary, Short-term, Integrated, LRA.
    Fixed stereo, K-weighted by two biquads per channel.
    Coefficients are derived per sample rate, like libebur128.

    Energy accumulates in 100 ms sub-blocks.
    Momentary is the last 400 ms, short-term 3 s. Ungated.
    Integrated and LRA gate over 0.1 LU histograms.
    Fixed memory, and nothing allocates after prepare().

    Integration ignores the active view: restarts would ruin it.
    Only reset() clears it. prepare() calls it too.
    Audio thread writes atomics. Message thread reads.
*/
class LoudnessMeter
{
public:
    // The leak detector macro suppresses the implicit constructor.
    LoudnessMeter() = default;

    // Message thread. Also clears all state, like reset().
    void prepare (double sampleRate);

    // Audio thread, no allocation. Tolerates mono.
    // Publishes all four readings per completed sub-block.
    void process (const juce::AudioBuffer<float>& buffer);

    // Clears state. Readings go to -100 LUFS and 0 LRA.
    void reset();

    [[nodiscard]] float getMomentaryLufs() const noexcept { return momentaryLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getShortTermLufs() const noexcept { return shortTermLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getIntegratedLufs() const noexcept { return integratedLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getLoudnessRange() const noexcept { return loudnessRange.load (std::memory_order_relaxed); }

private:
    // Direct Form I: stable enough for fixed coefficients.
    struct Biquad
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;

        float process (float x) noexcept
        {
            const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x;
            y2 = y1; y1 = y;
            return y;
        }

        void reset() noexcept { x1 = x2 = y1 = y2 = 0.0f; }
    };

    Biquad shelfL, highpassL, shelfR, highpassR;

    // Resolved in prepare().
    int subBlockSamples = 0;
    int subBlockFillCount = 0;
    double subBlockEnergyAccum = 0.0;   // K-weighted squares, both channels

    static constexpr int shortTermSubBlockCount = 30;   // 3000ms / 100ms
    std::array<double, shortTermSubBlockCount> subBlockEnergyRing {};
    int ringWrite = 0;
    int ringFilled = 0;   // valid entries so far, capped at shortTermSubBlockCount

    // 0.1 LU steps over [-70, +10] LUFS.
    static constexpr float histogramMinLufs = -70.0f;
    static constexpr float histogramMaxLufs = 10.0f;
    static constexpr float histogramBinWidth = 0.1f;
    static constexpr int histogramBinCount =
        (int) ((histogramMaxLufs - histogramMinLufs) / histogramBinWidth + 0.5f);

    std::array<uint32_t, histogramBinCount> gatingBlockHistogram {};   // 400ms blocks -> Integrated
    std::array<uint32_t, histogramBinCount> shortTermHistogram {};     // 3s blocks -> LRA

    [[nodiscard]] static int lufsToBin (float lufs) noexcept;
    [[nodiscard]] static float binToLufs (int bin) noexcept;
    [[nodiscard]] static float binToMeanSquare (int bin) noexcept;

    void recomputeIntegratedAndLra();

    std::atomic<float> momentaryLufs { -100.0f };
    std::atomic<float> shortTermLufs { -100.0f };
    std::atomic<float> integratedLufs { -100.0f };
    std::atomic<float> loudnessRange { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoudnessMeter)
};

} // namespace loom
