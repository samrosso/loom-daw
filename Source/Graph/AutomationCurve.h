#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace loom
{

/**
    One arrangement automation lane, flattened to song beats for the audio
    side (the removed spec 2026-11-05-arrangement-automation-design (git history)).

    Built on the message thread by ArrangementFlatten, handed to
    ModulationRouter inside an immutable shared_ptr, read on the audio
    thread. Header-only with no JUCE or Arrangement dependency, so Graph/
    can use it without depending on Arrangement/.

    Values are fractions of the knob's own sweep, [0, 1]: linear in the
    param's range, or in the knob's logarithmic taper for a logarithmic
    param. That is what the user sees and draws, so the curve matches the
    knob whatever the param's units.

    Outside every clip the lane has no value: the param falls back to its
    own knob value. Inside a clip the value is the clip's curve, holding
    its first point's value before that point and its last point's value
    after it.
*/
struct AutomationCurvePoint
{
    double ppq = 0.0;       // absolute song position, beats
    float value = 0.0f;     // [0, 1] fraction of the knob's sweep
    float tension = 0.0f;   // [-1, 1], bends the segment that starts here
};

struct AutomationCurveClip
{
    double startPpq = 0.0;
    double endPpq = 0.0;    // exclusive
    int firstPoint = 0;     // into AutomationCurve::points
    int numPoints = 0;      // >= 1
};

// The tension bend shared by the panel's drawing (ui/src/arrangement/
// automationMath.ts duplicates it, AGENTS.md gotcha #8) and the audio side.
// t in [0, 1] is the linear position across a segment. Tension 0 is a
// straight line; positive tension rises early (bulges toward the end
// value), negative rises late. The exponential family is symmetric:
// tension -c is tension c mirrored, so a drag up and back down lands on
// the same shape.
[[nodiscard]] inline float automationTensionShape (float t, float tension) noexcept
{
    const float k = 6.0f * std::clamp (tension, -1.0f, 1.0f);
    if (std::abs (k) < 1.0e-3f)
        return t;
    return (1.0f - std::exp (-k * t)) / (1.0f - std::exp (-k));
}

// A clip's value at `ppq`. `points` sorted by ppq, `count` >= 1.
[[nodiscard]] inline float evaluateAutomationPoints (const AutomationCurvePoint* points, int count, double ppq) noexcept
{
    if (count <= 0)
        return 0.0f;
    if (ppq <= points[0].ppq)
        return points[0].value;
    if (ppq >= points[count - 1].ppq)
        return points[count - 1].value;

    // The last point at or before `ppq`: a binary search, since a painted
    // clip can hold hundreds of points (arrangementLimits::maxPointsPerClip).
    // Same segment the old linear walk found, ties resolved the same way.
    // The early returns above keep `ppq` strictly inside the first and last
    // point, so i lands in [0, count - 2]; the clamp is only defensive.
    const auto* after = std::upper_bound (points, points + count, ppq,
                                          [] (double p, const AutomationCurvePoint& pt) { return p < pt.ppq; });
    const int i = std::clamp (static_cast<int> (after - points) - 1, 0, count - 2);

    const auto& a = points[i];
    const auto& b = points[i + 1];
    const double span = b.ppq - a.ppq;
    if (span <= 0.0)
        return b.value;

    const float t = static_cast<float> ((ppq - a.ppq) / span);
    return a.value + (b.value - a.value) * automationTensionShape (t, a.tension);
}

struct AutomationCurve
{
    std::vector<AutomationCurveClip> clips;    // sorted, never overlapping
    std::vector<AutomationCurvePoint> points;

    // The clip containing `ppq`, or -1 in a gap. Binary search: clips are
    // sorted by start and never overlap.
    [[nodiscard]] int clipIndexAt (double ppq) const noexcept
    {
        const auto it = std::upper_bound (clips.begin(), clips.end(), ppq,
                                          [] (double p, const AutomationCurveClip& c) { return p < c.startPpq; });
        if (it == clips.begin())
            return -1;
        const auto index = static_cast<int> (std::distance (clips.begin(), it)) - 1;
        return ppq < clips[(size_t) index].endPpq ? index : -1;
    }

    // The lane's value at `ppq`, or a negative number in a gap (no value:
    // the param keeps its knob value).
    [[nodiscard]] float valueAt (double ppq) const noexcept
    {
        const int index = clipIndexAt (ppq);
        if (index < 0)
            return -1.0f;
        const auto& c = clips[(size_t) index];
        return evaluateAutomationPoints (points.data() + c.firstPoint, c.numPoints, ppq);
    }
};

} // namespace loom
