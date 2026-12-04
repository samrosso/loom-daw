#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace loom
{

/**
    One automation lane in song beats, for audio.
    ArrangementFlatten builds it on the message thread.
    The audio thread reads it as immutable.
    No JUCE or Arrangement dependency, so Graph/ can use it.

    Values are [0, 1] of the knob's sweep.
    Log params use the knob's log taper.
    Gaps have no value: the knob value applies.
    Clip edges hold the first and last point.
*/
struct AutomationCurvePoint
{
    double ppq = 0.0;       // absolute song position, beats.
    float value = 0.0f;     // [0, 1] of the knob's sweep.
    float tension = 0.0f;   // [-1, 1], bends the following segment.
};

struct AutomationCurveClip
{
    double startPpq = 0.0;
    double endPpq = 0.0;    // exclusive.
    int firstPoint = 0;     // into AutomationCurve::points.
    int numPoints = 0;      // at least 1.
};

// Tension bend, duplicated in ui/src/arrangement/automationMath.ts.
// t is [0, 1] across a segment. Tension 0 is straight.
// Positive rises early, negative late. -c mirrors c.
[[nodiscard]] inline float automationTensionShape (float t, float tension) noexcept
{
    const float k = 6.0f * std::clamp (tension, -1.0f, 1.0f);
    if (std::abs (k) < 1.0e-3f)
        return t;
    return (1.0f - std::exp (-k * t)) / (1.0f - std::exp (-k));
}

// A clip's value at `ppq`. Points sorted, count >= 1.
[[nodiscard]] inline float evaluateAutomationPoints (const AutomationCurvePoint* points, int count, double ppq) noexcept
{
    if (count <= 0)
        return 0.0f;
    if (ppq <= points[0].ppq)
        return points[0].value;
    if (ppq >= points[count - 1].ppq)
        return points[count - 1].value;

    // Binary search: painted clips hold hundreds of points.
    // Early returns keep i in range; clamp is defensive.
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
    std::vector<AutomationCurveClip> clips;    // sorted, never overlapping.
    std::vector<AutomationCurvePoint> points;

    // Clip containing `ppq`, or -1 in a gap.
    [[nodiscard]] int clipIndexAt (double ppq) const noexcept
    {
        const auto it = std::upper_bound (clips.begin(), clips.end(), ppq,
                                          [] (double p, const AutomationCurveClip& c) { return p < c.startPpq; });
        if (it == clips.begin())
            return -1;
        const auto index = static_cast<int> (std::distance (clips.begin(), it)) - 1;
        return ppq < clips[(size_t) index].endPpq ? index : -1;
    }

    // Value at `ppq`, negative in a gap.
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
