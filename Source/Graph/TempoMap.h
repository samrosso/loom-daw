#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>
#include <limits>

namespace loom
{

// One tempo point of the Arrangement panel's tempo lane. `ramp` shapes the
// stretch that ENDS here: false holds the previous tempo and jumps at this
// point, true glides linearly (in beats) from the previous point's tempo.
struct TempoPoint
{
    double beats = 0.0;   // > 0: beat 0 always carries the project tempo
    double bpm = 120.0;
    bool ramp = false;
};

// A time signature change: from bar `bar` (0-based) on, a bar is
// `numerator` notes of 1/`denominator`, so numerator * 4 / denominator
// quarter notes. Beats (and tempo) are always quarter notes; see the meter
// DESIGN NOTE on TempoMap.
struct MeterChange
{
    int bar = 0;          // > 0: bar 0 always carries the project meter
    int numerator = 4;
    int denominator = 4;  // 2, 4, 8 or 16
};

namespace tempoMapLimits
{
    constexpr int maxTempoPoints = 256;
    constexpr int maxMeterChanges = 128;
    constexpr double minBpm = 20.0;      // same clamp as the toolbar's setTempo
    constexpr double maxBpm = 300.0;
    constexpr int minNumerator = 1;
    constexpr int maxNumerator = 32;
    constexpr int minDenominator = 2;
    constexpr int maxDenominator = 16;

    // The nearest of 2, 4, 8 and 16 (geometric midpoints).
    [[nodiscard]] constexpr int clampDenominator (int d) noexcept
    {
        return d >= 12 ? 16 : d >= 6 ? 8 : d >= 3 ? 4 : 2;
    }

    [[nodiscard]] constexpr int clampNumerator (int n) noexcept
    {
        return n < minNumerator ? minNumerator : n > maxNumerator ? maxNumerator : n;
    }

    // A bar's length in quarter notes. Always a multiple of 1/4, so exact
    // in a double, and so is every bar line.
    [[nodiscard]] constexpr double barBeats (int numerator, int denominator) noexcept
    {
        return (double) clampNumerator (numerator) * 4.0 / (double) clampDenominator (denominator);
    }
}

/**
    The song's tempo and meter maps: beats to seconds and back, the tempo
    at any beat, and where every bar line falls.

    Fixed capacity, so no method allocates, build() included: TransportState
    rebuilds one on the message thread and reads it from the audio thread
    (see its own DESIGN NOTE on the hand-off). Pure math otherwise, tested
    on its own in TempoMapTests.cpp.

    DESIGN NOTE, tempo ramps are linear in BEATS, not in time: the lane is
    drawn against beats, so a straight line on screen is a straight ramp in
    what plays. Time over a ramp has a closed form, 60/k * ln(T(b)/T0) with
    k the tempo slope per beat, and so has its inverse, so beat and time
    convert exactly both ways with no lookup table.

    DESIGN NOTE, a map with no tempo points computes exactly what the old
    single-tempo TransportState did, bit for bit: `0.0 + (s - 0.0) * bpm /
    60.0` rounds identically to `s * bpm / 60.0`. Processors reconstruct
    block-end positions from that formula and their tests compare exact
    sample offsets, so the constant case must not drift by even one ulp.

    DESIGN NOTE, meter changes are stored by bar, not by beat: a change can
    then never land mid-bar, so every bar is whole and the next bar line is
    always the current bar's start plus its length. Editing an earlier
    meter moves a later change's beat with it, as in most DAWs.

    DESIGN NOTE, odd meters keep quarter-note beats: tempo, positions and
    every "beats" value stay in quarter notes whatever the denominator, as
    Ableton and Logic do. A 7/8 bar is 3.5 beats long, so a bar line can
    fall mid-beat. Only the click (clickAtOrAfter) and the UI's beat grid
    count in the meter's own unit, 4 / denominator beats. Denominators are
    2, 4, 8 and 16, so every bar line is a multiple of 1/4 beat and exact.
*/
class TempoMap
{
public:
    TempoMap() noexcept { build (120.0, nullptr, 0, 4, 4, nullptr, 0); }

    // Bar 0 in N/4.
    void build (double baseBpm, const TempoPoint* points, int numPoints,
                int baseNumerator, const MeterChange* meters, int numMeters) noexcept
    {
        build (baseBpm, points, numPoints, baseNumerator, 4, meters, numMeters);
    }

    // `points` sorted by beats, every beats > 0; `meters` sorted by bar,
    // every bar > 0 (ArrangementFlatten's normalization guarantees both).
    // Out-of-order or out-of-range entries are skipped, never trusted.
    void build (double baseBpm, const TempoPoint* points, int numPoints,
                int baseNumerator, int baseDenominator, const MeterChange* meters, int numMeters) noexcept
    {
        const double base = clampBpm (baseBpm);
        segments[0] = { 0.0, 0.0, base, base };
        numSegments = 1;

        for (int i = 0; i < numPoints && numSegments < (int) segments.size(); ++i)
        {
            const auto& p = points[i];
            auto& prev = segments[(size_t) numSegments - 1];
            if (! (p.beats > prev.startBeat) || ! std::isfinite (p.beats))
                continue;

            // The new segment goes in first: whether `prev` is a ramp, and
            // its slope, both read the segment after it.
            const double bpm = clampBpm (p.bpm);
            prev.endBpm = p.ramp ? bpm : prev.startBpm;
            auto& next = segments[(size_t) numSegments];
            next = { p.beats, 0.0, bpm, bpm };
            ++numSegments;
            next.startSeconds = prev.startSeconds + segmentSeconds (prev, p.beats - prev.startBeat);
        }

        meterSegments[0] = makeMeterSegment (0, 0.0, baseNumerator, baseDenominator);
        numMeterSegments = 1;

        for (int i = 0; i < numMeters && numMeterSegments < (int) meterSegments.size(); ++i)
        {
            const auto& m = meters[i];
            const auto& prev = meterSegments[(size_t) numMeterSegments - 1];
            if (m.bar <= prev.startBar)
                continue;

            const double startBeat = prev.startBeat + (double) (m.bar - prev.startBar) * prev.barBeats;
            meterSegments[(size_t) numMeterSegments] = makeMeterSegment (m.bar, startBeat, m.numerator, m.denominator);
            ++numMeterSegments;
        }
    }

    [[nodiscard]] double getBaseBpm() const noexcept { return segments[0].startBpm; }
    [[nodiscard]] int getBaseNumerator() const noexcept { return meterSegments[0].numerator; }
    [[nodiscard]] int getBaseDenominator() const noexcept { return meterSegments[0].denominator; }

    // True when the whole song plays at one tempo.
    [[nodiscard]] bool hasConstantTempo() const noexcept { return numSegments == 1; }

    // --- tempo ---------------------------------------------------------------

    [[nodiscard]] double secondsAtBeat (double beats) const noexcept
    {
        const auto& seg = segments[(size_t) segmentAtBeat (beats)];
        return seg.startSeconds + segmentSeconds (seg, beats - seg.startBeat);
    }

    [[nodiscard]] double beatAtSeconds (double seconds) const noexcept
    {
        const auto& seg = segments[(size_t) segmentAtSeconds (seconds)];
        const double t = seconds - seg.startSeconds;

        if (isRamp (seg))
        {
            const double k = slope (seg);
            return seg.startBeat + seg.startBpm * (std::exp (k * t / 60.0) - 1.0) / k;
        }
        return seg.startBeat + t * seg.startBpm / 60.0;
    }

    [[nodiscard]] double bpmAtBeat (double beats) const noexcept
    {
        const auto& seg = segments[(size_t) segmentAtBeat (beats)];
        if (! isRamp (seg))
            return seg.startBpm;
        return seg.startBpm + slope (seg) * juce::jmax (0.0, beats - seg.startBeat);
    }

    // True when `beats` lies inside a ramp rather than at a held tempo.
    [[nodiscard]] bool isRampAtBeat (double beats) const noexcept
    {
        return isRamp (segments[(size_t) segmentAtBeat (beats)]);
    }

    // The first tempo point strictly after `beats`, or +infinity. Passes
    // stop here, so no render pass ever spans a tempo jump.
    [[nodiscard]] double nextTempoPointAfter (double beats) const noexcept
    {
        const int i = segmentAtBeat (beats) + 1;
        return i < numSegments ? segments[(size_t) i].startBeat : std::numeric_limits<double>::infinity();
    }

    // --- meter ---------------------------------------------------------------

    struct BarPosition
    {
        int bar = 0;               // 0-based
        double startBeat = 0.0;    // where that bar begins
        int numerator = 4;
        int denominator = 4;
        double lengthBeats = 4.0;  // numerator * 4 / denominator

        // One count of the meter, in beats: 0.5 in 7/8.
        [[nodiscard]] double unitBeats() const noexcept { return 4.0 / (double) denominator; }
    };

    // `epsilon` lets a position a hair short of a bar line (float noise in
    // a UI-facing readout) count as that bar. Boundary counting passes 0.
    [[nodiscard]] BarPosition barAt (double beats, double epsilon = barEpsilon) const noexcept
    {
        const double b = juce::jmax (0.0, beats);
        int lo = 0;
        for (int i = 1; i < numMeterSegments; ++i)
            if (meterSegments[(size_t) i].startBeat <= b + epsilon)
                lo = i;

        const auto& seg = meterSegments[(size_t) lo];
        const int barsIn = (int) std::floor ((b - seg.startBeat) / seg.barBeats + epsilon);
        const int bar = seg.startBar + juce::jmax (0, barsIn);
        return { bar, seg.startBeat + (double) (bar - seg.startBar) * seg.barBeats,
                 seg.numerator, seg.denominator, seg.barBeats };
    }

    // True when every bar of the song is `lengthBeats` quarter notes long
    // (4/4, but also 2/2 or 8/8, for 4.0).
    [[nodiscard]] bool hasUniformBars (double lengthBeats) const noexcept
    {
        for (int i = 0; i < numMeterSegments; ++i)
            if (meterSegments[(size_t) i].barBeats != lengthBeats)
                return false;
        return true;
    }

    // --- click ---------------------------------------------------------------
    // The meter's own counts: every 4 / denominator beats from each bar's
    // start. 7/8 counts 7 eighths, 3/2 counts 3 halves.

    struct Click
    {
        double beat = 0.0;
        bool downbeat = false;
    };

    // The first count at or after `beats`, within `epsilon`.
    [[nodiscard]] Click clickAtOrAfter (double beats, double epsilon = barEpsilon) const noexcept
    {
        const auto bar = barAt (beats, epsilon);
        const int k = juce::jmax (0, (int) std::ceil ((beats - bar.startBeat) / bar.unitBeats() - epsilon));
        return clickInBar (bar, k);
    }

    // The first count after `beats` by more than `epsilon`.
    [[nodiscard]] Click clickAfter (double beats, double epsilon = barEpsilon) const noexcept
    {
        const auto bar = barAt (beats, epsilon);
        const int k = juce::jmax (0, (int) std::floor ((beats - bar.startBeat) / bar.unitBeats() + epsilon) + 1);
        return clickInBar (bar, k);
    }

    [[nodiscard]] double beatOfBar (int bar) const noexcept
    {
        const int b = juce::jmax (0, bar);
        int lo = 0;
        for (int i = 1; i < numMeterSegments; ++i)
            if (meterSegments[(size_t) i].startBar <= b)
                lo = i;

        const auto& seg = meterSegments[(size_t) lo];
        return seg.startBeat + (double) (b - seg.startBar) * seg.barBeats;
    }

private:
    struct Segment
    {
        double startBeat;
        double startSeconds;
        double startBpm;
        double endBpm;   // == startBpm for a held segment; the next point's tempo for a ramp
    };

    struct MeterSegment
    {
        int startBar;
        double startBeat;
        int numerator;
        int denominator;
        double barBeats;
    };

    [[nodiscard]] static MeterSegment makeMeterSegment (int startBar, double startBeat, int numerator, int denominator) noexcept
    {
        const int n = tempoMapLimits::clampNumerator (numerator);
        const int d = tempoMapLimits::clampDenominator (denominator);
        return { startBar, startBeat, n, d, tempoMapLimits::barBeats (n, d) };
    }

    // Count `k` of `bar`, rolling over to the next bar line past its last.
    [[nodiscard]] static Click clickInBar (const BarPosition& bar, int k) noexcept
    {
        if (k >= bar.numerator)
            return { bar.startBeat + bar.lengthBeats, true };
        return { bar.startBeat + (double) k * bar.unitBeats(), k == 0 };
    }

    static constexpr double barEpsilon = 1.0e-9;

    // Only guards the math: the [minBpm, maxBpm] range is enforced where
    // tempos are edited (ProjectController::setTempo, normalization), and
    // tests drive tempos outside it.
    [[nodiscard]] static double clampBpm (double bpm) noexcept
    {
        return std::isfinite (bpm) && bpm > 0.0 ? bpm : 120.0;
    }

    // A ramp too shallow to matter is treated as held: 60/k * ln(...)
    // loses everything to cancellation as k goes to zero.
    [[nodiscard]] bool isRamp (const Segment& seg) const noexcept
    {
        return std::abs (seg.endBpm - seg.startBpm) > 1.0e-9 && (&seg - segments.data()) + 1 < numSegments;
    }

    [[nodiscard]] double slope (const Segment& seg) const noexcept
    {
        const auto& next = segments[(size_t) (&seg - segments.data()) + 1];
        return (seg.endBpm - seg.startBpm) / (next.startBeat - seg.startBeat);
    }

    // Seconds from a segment's start to `beatsIn` beats into it.
    [[nodiscard]] double segmentSeconds (const Segment& seg, double beatsIn) const noexcept
    {
        if (isRamp (seg) && beatsIn > 0.0)
        {
            const double k = slope (seg);
            return 60.0 / k * std::log ((seg.startBpm + k * beatsIn) / seg.startBpm);
        }
        return beatsIn * 60.0 / seg.startBpm;
    }

    // The last segment starting at or before `beats` (segment 0 for
    // anything before the song start). Binary search: up to 257 segments.
    [[nodiscard]] int segmentAtBeat (double beats) const noexcept
    {
        int lo = 0, hi = numSegments - 1;
        while (lo < hi)
        {
            const int mid = (lo + hi + 1) / 2;
            if (segments[(size_t) mid].startBeat <= beats)
                lo = mid;
            else
                hi = mid - 1;
        }
        return lo;
    }

    [[nodiscard]] int segmentAtSeconds (double seconds) const noexcept
    {
        int lo = 0, hi = numSegments - 1;
        while (lo < hi)
        {
            const int mid = (lo + hi + 1) / 2;
            if (segments[(size_t) mid].startSeconds <= seconds)
                lo = mid;
            else
                hi = mid - 1;
        }
        return lo;
    }

    std::array<Segment, (size_t) tempoMapLimits::maxTempoPoints + 1> segments {};
    int numSegments = 1;
    std::array<MeterSegment, (size_t) tempoMapLimits::maxMeterChanges + 1> meterSegments {};
    int numMeterSegments = 1;
};

} // namespace loom
