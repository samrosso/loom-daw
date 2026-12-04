#pragma once

#include "../../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Triggered waveform capture for the Meter node's Oscilloscope view (Meter
    node views design Phase 4, the removed spec 2026-08-30-meter-node-views-design (git history)'s own "ScopeCapture" section).

    Captures the mono sum of the stereo bus MeterProcessor always hands it
    ((L+R)/2 - a scope shows one waveform shape, not two overlapping
    traces, matching ScopeView.tsx's single `<polyline>`). A rising
    zero-cross trigger with hysteresis (+-0.02 around 0) re-arms whenever the
    signal dips below the low threshold, then fires the instant it crosses
    back above the high one - the standard "stand still instead of sliding"
    behaviour for a periodic signal. A free-run fallback fires a capture
    unconditionally after 500ms with no trigger, so a signal with no usable
    crossing (pure DC, or silence) still shows *something* rather than
    leaving the view frozen forever.

    `windowMs` (kMeterScopeWindowParamId while ScopeSync is Off, or resolved
    from the live tempo + Division/Mod while it's On - see MeterProcessor's
    own comment) is forwarded from MeterProcessor::setParamValue/processBlock
    via setWindowMs, and resolved into a sample count only at the START of
    each new capture, never mid-capture - a runtime change takes effect on
    the NEXT trigger, so the fixed-capacity pending buffer prepare() sized
    (for maxWindowMsClamp, the worst case) can never be overrun. Every
    capture is decimated into a fixed number of min/max pairs the instant it
    completes - min/max rather than a plain strided pick, so a transient
    narrower than one decimation bucket still shows up in that bucket's own
    extreme value instead of being silently skipped (see the design spec's
    own "Min/max rather than plain decimation" sentence). That count is
    kMeterScopeFrameCount (128) or kMeterScopeFrameCountMax (512), chosen by
    setResolution (kMeterScopeQualityParamId's Low/High) - the backing
    minFrame/maxFrame arrays are always sized for the max so switching
    resolution live can never overrun them; copyFrame reports back exactly
    the currently-selected count.

    Runs only while the Oscilloscope view is active - process() is only
    ever called from MeterProcessor::processBlock's Scope-gated branch (see
    the design spec's own "Backend: MeterProcessor" table), so this class
    itself has no view-awareness of its own.

    Message-thread-write(setWindowMs/setResolution, plain atomics)/
    audio-thread-read and audio-thread-write(the published frame)/
    message-thread-read(copyFrame) atomic contract - same single-writer/
    single-reader shape every other analysis unit in this directory already
    establishes.
*/
class ScopeCapture
{
public:
    // Explicit - see LoudnessMeter.h's own comment for why
    // JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR's deleted copy
    // constructor otherwise suppresses the implicit default constructor.
    ScopeCapture() = default;

    // Message-thread only, like every other node's prepareToPlay. Allocates
    // the pending-capture buffer at maxWindowMsClamp's own worst case, sized
    // for `sampleRate` - never called again off the message thread, so this
    // is the one place this class is allowed to allocate.
    void prepare (double sampleRate, int maxBlockSize);

    // Message-thread call (mirrors every other Meter param's setParamValue
    // forward), read audio-thread-side via a plain atomic. Clamped to
    // [minWindowMs, maxWindowMsClamp] here, so an out-of-range param value
    // can never resolve into a pending-buffer overrun.
    void setWindowMs (float windowMs) noexcept;

    // Message-thread call (kMeterScopeQualityParamId's Low/High), read
    // audio-thread-side via a plain atomic. `highQuality` false ->
    // kMeterScopeFrameCount (128) buckets, true -> kMeterScopeFrameCountMax
    // (512) - takes effect on the NEXT publishFrame, same "resolved once per
    // capture, never mid-capture" contract setWindowMs already uses.
    void setResolution (bool highQuality) noexcept;

    // Audio-thread only, no allocation.
    void process (const juce::AudioBuffer<float>& buffer);

    // Message-thread only. Fills `minDest`/`maxDest` with exactly
    // getFrameCount() values each - meaningful only while the Oscilloscope
    // view is active (process() is only fed then); reads back whatever was
    // last published otherwise, all zero before the first capture completes.
    void copyFrame (float* minDest, float* maxDest) const noexcept;

    // Message-thread only. The number of leading entries copyFrame actually
    // publishes right now - kMeterScopeFrameCount or kMeterScopeFrameCountMax,
    // whichever setResolution last selected.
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

    bool armedForTrigger = false;       // has dipped below the low hysteresis threshold since the last fire
    int freeRunCounter = 0;

    // Always sized for the Quality "High" worst case - switching resolution
    // live can never overrun these; publishFrame/copyFrame only ever touch
    // the leading getFrameCount() entries.
    std::array<std::atomic<float>, (size_t) kMeterScopeFrameCountMax> minFrame {};
    std::array<std::atomic<float>, (size_t) kMeterScopeFrameCountMax> maxFrame {};

    void beginCapture() noexcept;
    void publishFrame() noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScopeCapture)
};

} // namespace loom
