#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>
#include <limits>

namespace loom
{

// One tempo point. `ramp` shapes the stretch ENDING here.
// True glides linearly in beats; false jumps.
struct TempoPoint
{
    double beats = 0.0;   // > 0: beat 0 carries the project tempo.
    double bpm = 120.0;
    bool ramp = false;
};

// Time signature from bar `bar`, 0-based.
// Beats and tempo are always quarter notes.
// See TempoMap's meter DESIGN NOTE.
struct MeterChange
{
    int bar = 0;          // > 0: bar 0 carries the project meter.
    int numerator = 4;
    int denominator = 4;  // 2, 4, 8 or 16.
};

namespace tempoMapLimits
{
    constexpr int maxTempoPoints = 256;
    constexpr int maxMeterChanges = 128;
    constexpr double minBpm = 20.0;      // same clamp as the toolbar's setTempo.
    constexpr double maxBpm = 300.0;
    constexpr int minNumerator = 1;
    constexpr int maxNumerator = 32;
    constexpr int minDenominator = 2;
    constexpr int maxDenominator = 16;

    // Nearest of 2, 4, 8, 16 by geometric midpoint.
    [[nodiscard]] constexpr int clampDenominator (int d) noexcept
    {
        return d >= 12 ? 16 : d >= 6 ? 8 : d >= 3 ? 4 : 2;
    }

    [[nodiscard]] constexpr int clampNumerator (int n) noexcept
    {
        return n < minNumerator ? minNumerator : n > maxNumerator ? maxNumerator : n;
    }

    // Bar length in quarters, a multiple of 1/4: exact.
    [[nodiscard]] constexpr double barBeats (int numerator, int denominator) noexcept
    {
        return (double) clampNumerator (numerator) * 4.0 / (double) clampDenominator (denominator);
    }
}

/**
    Tempo and meter maps: beats, seconds, bar lines.
    Fixed capacity, so nothing allocates, build() included.

    DESIGN NOTE: ramps are linear in BEATS, closed-form.
    DESIGN NOTE: constant tempo must match s * bpm / 60.
    Tests compare exact offsets, so no ulp drift.
    DESIGN NOTE: meter changes are stored by bar.
    So a change never lands mid-bar.
    DESIGN NOTE: beats are always quarter notes.
    Only click and UI grid count 4 / denominator.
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

    // Inputs sorted, with beats and bars > 0.
    // Bad entries are skipped, never trusted.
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

            // Insert first: ramp checks read the next segment.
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

    // True when `beats` lies inside a ramp.
    [[nodiscard]] bool isRampAtBeat (double beats) const noexcept
    {
        return isRamp (segments[(size_t) segmentAtBeat (beats)]);
    }

    // Next tempo point after `beats`, or +infinity.
    // Passes stop here.
    [[nodiscard]] double nextTempoPointAfter (double beats) const noexcept
    {
        const int i = segmentAtBeat (beats) + 1;
        return i < numSegments ? segments[(size_t) i].startBeat : std::numeric_limits<double>::infinity();
    }

    // --- meter ---------------------------------------------------------------

    struct BarPosition
    {
        int bar = 0;               // 0-based.
        double startBeat = 0.0;    // where that bar begins.
        int numerator = 4;
        int denominator = 4;
        double lengthBeats = 4.0;  // numerator * 4 / denominator.

        // One count of the meter, in beats: 0.5 in 7/8.
        [[nodiscard]] double unitBeats() const noexcept { return 4.0 / (double) denominator; }
    };

    // `epsilon` counts near-bar-line positions as that bar.
    // Boundary counting passes 0.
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

    // True when every bar is `lengthBeats` quarters long.
    [[nodiscard]] bool hasUniformBars (double lengthBeats) const noexcept
    {
        for (int i = 0; i < numMeterSegments; ++i)
            if (meterSegments[(size_t) i].barBeats != lengthBeats)
                return false;
        return true;
    }

    // --- click ---------------------------------------------------------------
    // Counts every 4 / denominator beats from bar starts.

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
        double endBpm;   // equals startBpm unless ramping to the next point.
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

    // Count `k` of `bar`, rolling into the next.
    [[nodiscard]] static Click clickInBar (const BarPosition& bar, int k) noexcept
    {
        if (k >= bar.numerator)
            return { bar.startBeat + bar.lengthBeats, true };
        return { bar.startBeat + (double) k * bar.unitBeats(), k == 0 };
    }

    static constexpr double barEpsilon = 1.0e-9;

    // Math guard only; edits enforce minBpm..maxBpm.
    [[nodiscard]] static double clampBpm (double bpm) noexcept
    {
        return std::isfinite (bpm) && bpm > 0.0 ? bpm : 120.0;
    }

    // Near-flat ramps are held, avoiding cancellation.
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

    // Binary search; segment 0 before song start.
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
