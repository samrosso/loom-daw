#pragma once

#include "../../Graph/GraphTypes.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loom
{

/**
    Correlation, stereo width, and goniometer points — three products from
    one pass over a stereo block, for the Meter node's Correlation and
    Goniometer views (Meter node views design Phase 4, the removed spec 2026-08-30-meter-node-views-design (git history)'s own "StereoAnalyzer"
    section).

    Correlation and width are both derived from three running sums —
    L*R, L*L, R*R — tracked as exponential moving averages rather than a
    literal fixed-length sliding window: an EMA needs O(1) memory (no ring
    buffer to size at prepare()), never allocates, and is the same
    "wall-clock time constant, not a literal window" approximation this
    codebase's own peak/RMS ballistics already use everywhere else (see
    LevelTapProcessor.cpp's decayExponentFor) — chosen deliberately over a
    literal window for consistency with that established pattern. ~300ms
    time constant, matching the app's own RMS smoothing time elsewhere.
    Correlation = covariance(L,R) / sqrt(var(L) * var(R)), clamped to
    [-1, 1]; width = side energy / mid energy, where side = (L-R)/2 and
    mid = (L+R)/2 — for identical L/R (mono-identical) side is always
    exactly 0, so width reads exactly 0 with no denominator-epsilon
    sensitivity (see the design spec's own "Width is 0 for mono" test).

    Both run unconditionally every block (two multiply-accumulates per
    sample, cheap — see the design spec's "Correlation and width run
    always" reasoning: both feed the Level view's own footer too, not just
    the Correlation view). Goniometer points are decimated fresh from THIS
    block alone (not accumulated across blocks, unlike ScopeCapture's own
    triggered capture) into a fixed kMeterGoniometerPointCount (192) L/R
    pairs, rotated 45 degrees (x = (L-R)/sqrt(2), y = (L+R)/sqrt(2)) so a
    mono signal draws a vertical line — the conventional goniometer
    orientation. Gated on the caller's own `captureGoniometerPoints` flag
    (MeterProcessor passes true only while the Goniometer view is active),
    since unlike correlation/width the point ring is genuinely wasted work
    on any other view.

    Message-thread-write-none/audio-thread-write/message-thread-read atomic
    contract — same single-writer/single-reader shape every other analysis
    unit in this directory already establishes.
*/
class StereoAnalyzer
{
public:
    // Explicit - see LoudnessMeter.h's own comment for why
    // JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR's deleted copy
    // constructor otherwise suppresses the implicit default constructor.
    StereoAnalyzer() = default;

    // Message-thread only, like every other node's prepareToPlay. Resolves
    // the EMA's per-sample smoothing coefficient from `sampleRate` and
    // clears every running sum.
    void prepare (double sampleRate);

    // Audio-thread only, no allocation. Updates the correlation/width EMAs
    // unconditionally; additionally decimates this block's own L/R pairs
    // into the goniometer point ring when `captureGoniometerPoints` is true.
    void process (const juce::AudioBuffer<float>& buffer, bool captureGoniometerPoints);

    [[nodiscard]] float getCorrelation() const noexcept { return correlation.load (std::memory_order_relaxed); }
    [[nodiscard]] float getWidth() const noexcept { return width.load (std::memory_order_relaxed); }

    // Message-thread only. Fills `xDest`/`yDest` with exactly
    // kMeterGoniometerPointCount values each — meaningful only while the
    // Goniometer view is active (process() is only asked to capture then);
    // reads back whatever was last published otherwise, all zero before the
    // first capturing block.
    void copyGoniometerPoints (float* xDest, float* yDest) const noexcept;

private:
    float smoothingCoeffPerSample = 0.0f;   // resolved once in prepare() from a ~300ms time constant

    float emaLR = 0.0f, emaLL = 0.0f, emaRR = 0.0f;
    float emaMid = 0.0f, emaSide = 0.0f;

    std::atomic<float> correlation { 0.0f };
    std::atomic<float> width { 0.0f };

    std::array<std::atomic<float>, (size_t) kMeterGoniometerPointCount> gonioX {};
    std::array<std::atomic<float>, (size_t) kMeterGoniometerPointCount> gonioY {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoAnalyzer)
};

} // namespace loom
