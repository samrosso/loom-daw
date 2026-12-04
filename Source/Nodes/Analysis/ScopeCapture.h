#pragma once

#include "../../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Triggered capture for the Oscilloscope view, mono summed.

    Rising zero-cross trigger with +-0.02 hysteresis.
    Free-runs after 500 ms, so DC or silence still shows.

    `windowMs` is latched when each capture starts.
    So the preallocated buffer never overruns.
    Min/max decimation keeps narrow transients visible.
    Frame arrays are sized for High quality.

    process() runs only while the view is active.
    Settings and the published frame cross via atomics.
*/
class ScopeCapture
{
public:
    // Needed: see LoudnessMeter's constructor.
    ScopeCapture() = default;

    // Message thread. The only allocation, at worst case size.
    void prepare (double sampleRate, int maxBlockSize);

    // Message thread. Clamped, so the buffer never overruns.
    void setWindowMs (float windowMs) noexcept;

    // Message thread. Applies from the next published frame.
    void setResolution (bool highQuality) noexcept;

    // Audio-thread only, no allocation.
    void process (const juce::AudioBuffer<float>& buffer);

    // Message thread. Fills getFrameCount() values each.
    // Stale or zero while the view is inactive.
    void copyFrame (float* minDest, float* maxDest) const noexcept;

    // Message thread. Entries copyFrame fills.
    [[nodiscard]] int getFrameCount() const noexcept
    { return highQualityActive.load (std::memory_order_relaxed) ? kMeterScopeFrameCountMax : kMeterScopeFrameCount; }

private:
    static constexpr float minWindowMs = 5.0f;
    static constexpr float maxWindowMsClamp = 2000.0f;
    static constexpr float triggerHysteresis = 0.02f;

    std::atomic<float> windowMsTarget { 30.0f };
    std::atomic<bool> highQualityActive { false };

    double sampleRateHz = 44100.0;
    int freeRunTimeoutSamples = 0;

    std::vector<float> pendingBuffer;   // capacity sized for maxWindowMsClamp in prepare()
    int pendingCapacity = 0;
    int pendingWindowSamples = 0;       // this in-flight capture's own resolved window length
    int pendingIndex = 0;
    bool capturing = false;

    bool armedForTrigger = false;       // dipped below low threshold since firing
    int freeRunCounter = 0;

    // Sized for High, so live switching never overruns.
    std::array<std::atomic<float>, (size_t) kMeterScopeFrameCountMax> minFrame {};
    std::array<std::atomic<float>, (size_t) kMeterScopeFrameCountMax> maxFrame {};

    void beginCapture() noexcept;
    void publishFrame() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScopeCapture)
};

} // namespace loom
