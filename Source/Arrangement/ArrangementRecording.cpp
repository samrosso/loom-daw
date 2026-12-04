#include "ArrangementRecording.h"

#include "../Graph/AutomationCurve.h"

#include <algorithm>
#include <cmath>

namespace loom
{

namespace
{
    constexpr double epsilon = 1.0e-6;

    ArrangementLane* findLane (ArrangementState& state, NodeId nodeId, bool automation, uint32_t paramId)
    {
        for (auto& lane : state.lanes)
            if (lane.nodeId == nodeId && ! lane.isNodePlacement() && lane.isAutomation() == automation
                && (! automation || lane.paramId == paramId))
                return &lane;
        return nullptr;
    }

    // A clip's curve value at clip-relative `offset`, the same evaluation
    // AutomationCurve uses on the audio side. Also returns the tension of
    // the segment `offset` falls in, so a cut keeps its bend direction.
    std::pair<float, float> curveAt (const std::vector<ArrangementAutomationPoint>& pts, double offset)
    {
        if (pts.empty())
            return { 0.5f, 0.0f };
        if (offset <= pts.front().offsetBeats)
            return { pts.front().value, pts.front().tension };
        if (offset >= pts.back().offsetBeats)
            return { pts.back().value, 0.0f };

        for (size_t i = 0; i + 1 < pts.size(); ++i)
        {
            const auto& a = pts[i];
            const auto& b = pts[i + 1];
            if (offset < b.offsetBeats)
            {
                const double span = b.offsetBeats - a.offsetBeats;
                if (span <= 0.0)
                    return { b.value, b.tension };
                const float t = static_cast<float> ((offset - a.offsetBeats) / span);
                return { a.value + (b.value - a.value) * automationTensionShape (t, a.tension), a.tension };
            }
        }
        return { pts.back().value, 0.0f };
    }

    // The part of `c` before song position `cut`, its curve kept in place.
    ArrangementClip leftOf (const ArrangementClip& c, double cut, bool automation)
    {
        ArrangementClip left = c;
        const double offset = cut - c.startBeats;
        left.lengthBeats = offset;
        if (automation)
        {
            const auto [value, tension] = curveAt (c.points, offset);
            juce::ignoreUnused (tension);
            left.points.clear();
            for (const auto& p : c.points)
                if (p.offsetBeats < offset - epsilon)
                    left.points.push_back (p);
            left.points.push_back ({ offset, value, 0.0f });
        }
        return left;
    }

    // The part of `c` from song position `cut` on, its curve kept in place.
    ArrangementClip rightOf (const ArrangementClip& c, double cut, bool automation, ArrangementItemId newId)
    {
        ArrangementClip right = c;
        right.id = newId;
        const double offset = cut - c.startBeats;
        right.startBeats = cut;
        right.lengthBeats = c.endBeats() - cut;
        if (automation)
        {
            const auto [value, tension] = curveAt (c.points, offset);
            right.points.clear();
            right.points.push_back ({ 0.0, value, tension });
            for (const auto& p : c.points)
                if (p.offsetBeats > offset + epsilon)
                    right.points.push_back ({ p.offsetBeats - offset, p.value, p.tension });
        }
        return right;
    }

    // Cuts every clip of `lane` overlapping [start, end) at both edges and
    // removes the parts inside, then inserts `take`. False when the lane
    // would pass the clip limit; `lane` is then unchanged.
    bool cutAndInsert (ArrangementLane& lane, ArrangementState& state, double start, double end,
                       std::vector<ArrangementClip> takes)
    {
        const bool automation = lane.isAutomation();
        auto nextId = state.nextId;

        std::vector<ArrangementClip> kept;
        kept.reserve (lane.clips.size() + takes.size() + 1);
        for (const auto& c : lane.clips)
        {
            const bool overlaps = c.startBeats < end - epsilon && c.endBeats() > start + epsilon;
            if (! overlaps)
            {
                kept.push_back (c);
                continue;
            }

            if (c.startBeats < start - arrangementMinClipBeats)
                kept.push_back (leftOf (c, start, automation));
            if (c.endBeats() > end + arrangementMinClipBeats)
                kept.push_back (rightOf (c, end, automation, nextId++));
        }

        for (auto& t : takes)
        {
            t.id = nextId++;
            kept.push_back (std::move (t));
        }

        if ((int) kept.size() > arrangementLimits::maxClipsPerLane)
            return false;

        std::stable_sort (kept.begin(), kept.end(),
                          [] (const ArrangementClip& a, const ArrangementClip& b) { return a.startBeats < b.startBeats; });
        lane.clips = std::move (kept);
        state.nextId = nextId;
        return true;
    }

    // Vertical distance of `p` from the straight line a-b, in value units.
    float verticalDistance (const AutomationTakePoint& p, const AutomationTakePoint& a, const AutomationTakePoint& b)
    {
        const double span = b.first - a.first;
        if (span <= 0.0)
            return std::abs (p.second - a.second);
        const double t = (p.first - a.first) / span;
        const double onLine = a.second + (b.second - a.second) * t;
        return (float) std::abs (p.second - onLine);
    }

    void rdp (const std::vector<AutomationTakePoint>& pts, size_t first, size_t last, float tolerance, std::vector<bool>& keep)
    {
        // Iterative, so a long take can never blow the stack.
        std::vector<std::pair<size_t, size_t>> stack { { first, last } };
        while (! stack.empty())
        {
            const auto [lo, hi] = stack.back();
            stack.pop_back();
            if (hi <= lo + 1)
                continue;

            float worst = -1.0f;
            size_t worstIndex = lo;
            for (size_t i = lo + 1; i < hi; ++i)
            {
                const float d = verticalDistance (pts[i], pts[lo], pts[hi]);
                if (d > worst)
                {
                    worst = d;
                    worstIndex = i;
                }
            }

            if (worst > tolerance)
            {
                keep[worstIndex] = true;
                stack.push_back ({ lo, worstIndex });
                stack.push_back ({ worstIndex, hi });
            }
        }
    }
}

std::vector<AutomationTakePoint> thinAutomationTakePoints (const std::vector<AutomationTakePoint>& points, float tolerance,
                                                          int maxPoints)
{
    if (points.size() <= 2)
        return points;

    maxPoints = juce::jmax (2, maxPoints);
    tolerance = juce::jmax (1.0e-6f, tolerance);

    for (int attempt = 0; attempt < 32; ++attempt)
    {
        std::vector<bool> keep (points.size(), false);
        keep.front() = true;
        keep.back() = true;
        rdp (points, 0, points.size() - 1, tolerance, keep);

        std::vector<AutomationTakePoint> out;
        for (size_t i = 0; i < points.size(); ++i)
            if (keep[i])
                out.push_back (points[i]);

        if ((int) out.size() <= maxPoints)
            return out;
        tolerance *= 2.0f;
    }

    return { points.front(), points.back() };
}

ArrangementTakeResult applyAutomationTake (ArrangementState& state, NodeId nodeId, uint32_t paramId, double start, double end,
                                           std::vector<AutomationTakePoint> points)
{
    auto* lane = findLane (state, nodeId, true, paramId);
    if (lane == nullptr)
        return ArrangementTakeResult::noLane;

    start = juce::jmax (0.0, start);
    if (! std::isfinite (start) || ! std::isfinite (end) || end - start < arrangementMinClipBeats - epsilon || points.empty())
        return ArrangementTakeResult::tooShort;

    points.erase (std::remove_if (points.begin(), points.end(),
                                  [] (const AutomationTakePoint& p) { return ! std::isfinite (p.first) || ! std::isfinite (p.second); }),
                  points.end());
    if (points.empty())
        return ArrangementTakeResult::tooShort;

    for (auto& p : points)
    {
        p.first = juce::jlimit (start, end, p.first);
        p.second = juce::jlimit (0.0f, 1.0f, p.second);
    }
    std::stable_sort (points.begin(), points.end(),
                      [] (const AutomationTakePoint& a, const AutomationTakePoint& b) { return a.first < b.first; });

    // Hold to close: the last value runs flat to the close.
    if (points.back().first < end - epsilon)
        points.push_back ({ end, points.back().second });
    // And from the open, should the first stamp land late.
    if (points.front().first > start + epsilon)
        points.insert (points.begin(), { start, points.front().second });

    points = thinAutomationTakePoints (points, automationTakeThinTolerance, arrangementLimits::maxPointsPerClip);

    ArrangementClip take;
    take.name = automationTakeClipName;
    take.colour = lane->colour;
    take.startBeats = start;
    take.lengthBeats = end - start;
    for (const auto& [beats, value] : points)
        take.points.push_back ({ beats - start, value, 0.0f });

    auto next = state;
    auto* nextLane = findLane (next, nodeId, true, paramId);
    if (! cutAndInsert (*nextLane, next, start, end, { std::move (take) }))
        return ArrangementTakeResult::tooManyClips;

    state = std::move (next);
    return ArrangementTakeResult::written;
}

ArrangementTakeResult applySwitchTake (ArrangementState& state, NodeId nodeId, double start, double end,
                                       const std::vector<SwitchTakeChange>& changes)
{
    auto* lane = findLane (state, nodeId, false, 0);
    if (lane == nullptr)
        return ArrangementTakeResult::noLane;

    start = juce::jmax (0.0, start);
    if (! std::isfinite (start) || ! std::isfinite (end) || end - start < arrangementMinClipBeats - epsilon)
        return ArrangementTakeResult::tooShort;

    auto sorted = changes;
    std::stable_sort (sorted.begin(), sorted.end(),
                      [] (const SwitchTakeChange& a, const SwitchTakeChange& b) { return a.first < b.first; });

    // Each input runs until the next change or the close. Equal neighbours
    // merge; a Stop leaves a gap, which a switch lane plays as Off.
    std::vector<ArrangementClip> clips;
    for (size_t i = 0; i < sorted.size(); ++i)
    {
        const double from = juce::jlimit (start, end, sorted[i].first);
        const double to = i + 1 < sorted.size() ? juce::jlimit (start, end, sorted[i + 1].first) : end;
        const PortId port = sorted[i].second;
        if (to - from <= epsilon || port == 0 || port == switchStopPortId)
            continue;

        if (! clips.empty() && clips.back().inputPort == port && std::abs (clips.back().endBeats() - from) <= epsilon)
        {
            clips.back().lengthBeats = to - clips.back().startBeats;
            continue;
        }

        ArrangementClip c;
        c.colour = lane->colour;
        c.startBeats = from;
        c.lengthBeats = to - from;
        c.kind = ArrangementSegmentKind::Input;
        c.inputPort = port;
        clips.push_back (std::move (c));
    }

    clips.erase (std::remove_if (clips.begin(), clips.end(),
                                 [] (const ArrangementClip& c) { return c.lengthBeats < arrangementMinClipBeats - epsilon; }),
                 clips.end());

    auto next = state;
    auto* nextLane = findLane (next, nodeId, false, 0);
    if (! cutAndInsert (*nextLane, next, start, end, std::move (clips)))
        return ArrangementTakeResult::tooManyClips;

    state = std::move (next);
    return ArrangementTakeResult::written;
}

} // namespace loom
