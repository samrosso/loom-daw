#pragma once

#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <memory>

namespace loom
{

/**
    4x oversampled true peak, shared by Meter and Output.
    One implementation, so they never disagree.

    Allocates only in prepare(). process() is RT-safe.
    Publishes Left and Right. Mono mirrors into Right.
    Ballistics match LevelTapProcessor::level.

    Audio thread writes atomics. Message thread reads.
*/
class TruePeakDetector
{
public:
    explicit TruePeakDetector (int numChannels);

    // Message thread. The only allocation.
    void prepare (double sampleRate, int maxBlockSize);

    // Audio thread, no allocation.
    // No-op on channel mismatch or oversized blocks.
    void process (const juce::AudioBuffer<float>& buffer);

    [[nodiscard]] float getTruePeakLeft() const noexcept
    { return truePeakLeft.load (std::memory_order_relaxed); }
    [[nodiscard]] float getTruePeakRight() const noexcept
    { return truePeakRight.load (std::memory_order_relaxed); }

    // Audio thread. Last block's peak, without release.
    // So a cleared latch never re-takes decaying peaks.
    [[nodiscard]] float getLastBlockPeak() const noexcept { return lastBlockPeak; }

private:
    const int numChannelsAtConstruction;
    int preparedChannels = 0;
    int preparedBlockSize = 0;

    // Duplicated from decayExponentFor, so releases stay independent.
    float peakDecayExponent = 0.0f;

    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler;
    bool filterIsClear = true;   // oversampler reset since the last non-silent block

    std::atomic<float> truePeakLeft { 0.0f };
    std::atomic<float> truePeakRight { 0.0f };
    float lastBlockPeak = 0.0f;   // audio thread only

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TruePeakDetector)
};

} // namespace loom
