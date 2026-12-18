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

    // Per-block state for valueAtWalked. Start default-constructed.
    struct Cursor
    {
        int lastStarted = -2;   // last clip with startPpq <= ppq; -2 unset.
        int segment = 0;
        int loadedSegment = -1;
        int loadedClip = -1;
        double aPpq = 0.0;
        double span = 0.0;
        float aValue = 0.0f;
        float delta = 0.0f;
        float k = 0.0f;
        float denom = 1.0f;
        bool straight = true;
    };

    // Equals valueAt for non-decreasing ppq.
    [[nodiscard]] float valueAtWalked (double ppq, Cursor& cur) const noexcept
    {
        const int clipCount = (int) clips.size();
        if (cur.lastStarted == -2 || (cur.lastStarted >= 0 && ppq < clips[(size_t) cur.lastStarted].startPpq))
        {
            const auto it = std::upper_bound (clips.begin(), clips.end(), ppq,
                                              [] (double p, const AutomationCurveClip& c) { return p < c.startPpq; });
            cur.lastStarted = (int) std::distance (clips.begin(), it) - 1;
        }
        else
        {
            while (cur.lastStarted + 1 < clipCount && clips[(size_t) (cur.lastStarted + 1)].startPpq <= ppq)
                ++cur.lastStarted;
        }

        const int index = cur.lastStarted;
        if (index < 0 || ! (ppq < clips[(size_t) index].endPpq))
            return -1.0f;

        const auto& c = clips[(size_t) index];
        const auto* pts = points.data() + c.firstPoint;
        const int count = c.numPoints;
        if (count <= 0)
            return 0.0f;
        if (ppq <= pts[0].ppq)
            return pts[0].value;
        if (ppq >= pts[count - 1].ppq)
            return pts[count - 1].value;

        if (cur.loadedClip != index || cur.segment > count - 2 || ppq < pts[cur.segment].ppq)
        {
            const auto* after = std::upper_bound (pts, pts + count, ppq,
                                                  [] (double p, const AutomationCurvePoint& pt) { return p < pt.ppq; });
            cur.segment = std::clamp (static_cast<int> (after - pts) - 1, 0, count - 2);
            cur.loadedClip = index;
            cur.loadedSegment = -1;
        }
        else
        {
            while (cur.segment < count - 2 && pts[cur.segment + 1].ppq <= ppq)
                ++cur.segment;
        }

        const auto& a = pts[cur.segment];
        const auto& b = pts[cur.segment + 1];
        if (cur.loadedSegment != cur.segment)
        {
            cur.loadedSegment = cur.segment;
            cur.aPpq = a.ppq;
            cur.span = b.ppq - a.ppq;
            cur.aValue = a.value;
            cur.delta = b.value - a.value;
            cur.k = 6.0f * std::clamp (a.tension, -1.0f, 1.0f);
            cur.straight = std::abs (cur.k) < 1.0e-3f;
            cur.denom = cur.straight ? 1.0f : 1.0f - std::exp (-cur.k);
        }

        if (cur.span <= 0.0)
            return b.value;

        const float t = static_cast<float> ((ppq - cur.aPpq) / cur.span);
        const float shape = cur.straight ? t : (1.0f - std::exp (-cur.k * t)) / cur.denom;
        return cur.aValue + cur.delta * shape;
    }
};

} // namespace loom
