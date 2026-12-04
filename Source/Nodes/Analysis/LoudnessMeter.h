#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    ITU-R BS.1770-4 loudness metering — Momentary/Short-term/Integrated LUFS
    and Loudness Range (LRA), for the Meter node's Loudness view (Meter node
    views design Phase 4, the removed spec 2026-08-30-meter-node-views-design (git history)'s own "LoudnessMeter" section).

    Fixed stereo (matches MeterProcessor's own fixed 2-channel bus - see that
    class's comment). Two cascaded biquads per channel do the K-weighting
    (a high-shelf around 1.7kHz followed by a high-pass around 38Hz);
    coefficients are re-derived from the sample rate in prepare() via the
    standard pre-warped-bilinear-transform formulas (the same general-
    sample-rate derivation libebur128 and most other non-48kHz-only BS.1770
    implementations use), not the fixed 48kHz-only coefficients the ITU
    document tabulates directly - Loom runs at whatever rate the audio
    device is opened at.

    Energy is accumulated into fixed-length "sub-blocks" of 100ms
    (subBlockSamples, resolved from the sample rate in prepare()). Momentary
    loudness is the last 4 sub-blocks (400ms); short-term is the last 30
    (3s) - both computed unconditionally every time a sub-block completes,
    with NO gating, matching what a "Momentary"/"Short-term" numeric readout
    conventionally shows. Integrated loudness and LRA both need a gated
    distribution instead of a running mean (see the design spec's own
    "Both gating and LRA need a distribution, not a running mean"), so
    every completed sub-block additionally adds its (ungated, un-gated)
    400ms-window loudness into a fixed-size 0.1 LU histogram
    (gatingBlockHistogram) and its 3s-window loudness into a second
    histogram (shortTermHistogram) - both sized once at construction, so
    nothing here ever allocates past prepare(). The two-stage
    absolute/relative gate and the P10/P95 percentile scan for LRA both run
    over these histograms rather than over raw per-block values, which is
    also the standard efficient implementation technique for a
    "session-long, unbounded block count, fixed memory" loudness gate (the
    same approach ffmpeg's own ebur128 filter and other production BS.1770
    implementations use) - the 0.1 LU quantization this trades away is
    exactly the resolution the design spec's own histogram paragraph
    accepts.

    Integration runs continuously regardless of which Meter view is active -
    process() is called from MeterProcessor::processBlock's "always" section
    (never gated on activeView), matching the design spec's own "Loudness:
    always... integrated loudness is meaningless if it restarts on a tab
    change" reasoning. reset() is the only thing that clears the histograms/
    integrated state - deliberately never called from prepare() on a routine
    sample-rate change alone; MeterProcessor calls it once from its own
    prepareToPlay(), which already treats every prepareToPlay as a fresh
    session, matching every other atomic reset in this codebase (see
    MeterProcessor.cpp's own peakLeft/peakRight/rmsLeft/rmsRight reset).

    Message-thread-write-none/audio-thread-write/message-thread-read atomic
    contract for every getter - same single-writer/single-reader shape every
    other analysis unit in this directory already establishes.
*/
class LoudnessMeter
{
public:
    // Explicit, even though it does nothing beyond the default member
    // initializers below - JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR's
    // own deleted copy constructor counts as a user-declared constructor,
    // which suppresses the implicitly-generated default constructor unless
    // one is declared here too.
    LoudnessMeter() = default;

    // Message-thread only, like every other node's prepareToPlay - resolves
    // the K-weighting coefficients and the 100ms sub-block sample count from
    // `sampleRate`, and clears every running/gated state (equivalent to
    // reset()).
    void prepare (double sampleRate);

    // Audio-thread only, no allocation. Feeds every sample of `buffer`
    // (stereo, or mono mirrored into both channels' K-weighting state -
    // MeterProcessor's own bus is always stereo, but this class tolerates
    // fewer channels defensively) through the K-weighting filters and
    // accumulates weighted energy; whenever a 100ms sub-block completes,
    // recomputes momentary/short-term/integrated/LRA and publishes all four
    // to their own atomics.
    void process (const juce::AudioBuffer<float>& buffer);

    // Clears every running sub-block/history/histogram
    // state and republishes all four readings at the silence floor
    // (-100 LUFS momentary/short-term/integrated, 0 LRA) - the explicit
    // "not persisted, session-only, reset only by an explicit reset" state
    // the design spec's own "Descriptor and persistence" section describes
    // for clip count/max-peak latch applies here too, for the same reason.
    void reset();

    [[nodiscard]] float getMomentaryLufs() const noexcept { return momentaryLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getShortTermLufs() const noexcept { return shortTermLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getIntegratedLufs() const noexcept { return integratedLufs.load (std::memory_order_relaxed); }
    [[nodiscard]] float getLoudnessRange() const noexcept { return loudnessRange.load (std::memory_order_relaxed); }

private:
    // Direct-Form-I biquad - plenty stable for a fixed, well-conditioned
    // K-weighting filter (no coefficient modulation, ever).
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

    // 100ms sub-blocks, resolved from the sample rate in prepare(). Momentary
    // = last 4 (400ms), short-term = last 30 (3s) - see this class's own
    // comment.
    int subBlockSamples = 0;
    int subBlockFillCount = 0;
    double subBlockEnergyAccum = 0.0;   // sum of squares (both channels, K-weighted) this sub-block

    static constexpr int shortTermSubBlockCount = 30;   // 3000ms / 100ms
    std::array<double, shortTermSubBlockCount> subBlockEnergyRing {};
    int ringWrite = 0;
    int ringFilled = 0;   // valid entries so far, capped at shortTermSubBlockCount

    // 0.1 LU histogram over [-70, +10] LUFS - see this class's own comment.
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
