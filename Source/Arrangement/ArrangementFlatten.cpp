#include "ArrangementFlatten.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace loom
{

namespace
{
    constexpr double epsilon = 1.0e-6;

    // An automation clip's points: finite, clamped into the clip and their
    // ranges, sorted, capped, at least one. A clip with none gets one flat
    // point at the middle of the sweep, so it always has a value.
    void normalizePoints (ArrangementClip& c)
    {
        auto& pts = c.points;
        pts.erase (std::remove_if (pts.begin(), pts.end(),
                                   [] (const ArrangementAutomationPoint& p)
                                   {
                                       return ! std::isfinite (p.offsetBeats) || ! std::isfinite (p.value)
                                           || ! std::isfinite (p.tension);
                                   }),
                   pts.end());

        for (auto& p : pts)
        {
            p.offsetBeats = juce::jlimit (0.0, c.lengthBeats, p.offsetBeats);
            p.value = juce::jlimit (0.0f, 1.0f, p.value);
            p.tension = juce::jlimit (-1.0f, 1.0f, p.tension);
        }

        std::stable_sort (pts.begin(), pts.end(),
                          [] (const ArrangementAutomationPoint& a, const ArrangementAutomationPoint& b)
                          { return a.offsetBeats < b.offsetBeats; });

        if ((int) pts.size() > arrangementLimits::maxPointsPerClip)
            pts.resize ((size_t) arrangementLimits::maxPointsPerClip);

        if (pts.empty())
            pts.push_back ({ 0.0, 0.5f, 0.0f });
    }

    void normalizeClips (std::vector<ArrangementClip>& clips, const std::vector<PortId>& inputPorts, bool automation,
                         double maxSongBeats)
    {
        clips.erase (std::remove_if (clips.begin(), clips.end(),
                                     [maxSongBeats] (const ArrangementClip& c)
                                     {
                                         return ! std::isfinite (c.startBeats) || ! std::isfinite (c.lengthBeats)
                                             || c.lengthBeats < arrangementMinClipBeats - epsilon
                                             || c.startBeats >= maxSongBeats;
                                     }),
                     clips.end());

        for (auto& c : clips)
        {
            c.startBeats = juce::jmax (0.0, c.startBeats);
            c.lengthBeats = juce::jmin (c.lengthBeats, maxSongBeats - c.startBeats);
            c.name = c.name.trim();
            c.colour = normalizeArrangementColour (c.colour, ArrangementClip{}.colour);

            if (automation)
            {
                // The switch fields mean nothing here; pinned so equality
                // and persistence never see noise in them.
                c.kind = ArrangementSegmentKind::Auto;
                c.inputPort = 0;
                continue;
            }

            c.points.clear();

            const int kindValue = static_cast<int> (c.kind);
            if (kindValue < 0 || kindValue > 2)
                c.kind = ArrangementSegmentKind::Auto;

            // Same pruning spirit as removeMidiSwitchInput pruning rotation
            // steps: an input that no longer exists falls back to Auto.
            if (c.kind == ArrangementSegmentKind::Input
                && std::find (inputPorts.begin(), inputPorts.end(), c.inputPort) == inputPorts.end())
                c.kind = ArrangementSegmentKind::Auto;

            if (c.kind != ArrangementSegmentKind::Input)
                c.inputPort = 0;
        }

        std::stable_sort (clips.begin(), clips.end(),
                          [] (const ArrangementClip& a, const ArrangementClip& b) { return a.startBeats < b.startBeats; });

        // No overlap: a clip starting inside the previous one loses the
        // overlapped part, and disappears if nothing usable is left.
        std::vector<ArrangementClip> kept;
        kept.reserve (clips.size());
        for (auto& c : clips)
        {
            if (! kept.empty())
            {
                const double prevEnd = kept.back().endBeats();
                if (c.startBeats < prevEnd - epsilon)
                {
                    const double end = c.endBeats();
                    const double cut = prevEnd - c.startBeats;
                    c.startBeats = prevEnd;
                    c.lengthBeats = end - prevEnd;
                    if (c.lengthBeats < arrangementMinClipBeats - epsilon)
                        continue;

                    // The curve stays where it was in the song: shift it
                    // with the new start. normalizePoints() clamps what
                    // falls before it.
                    for (auto& p : c.points)
                        p.offsetBeats -= cut;
                }
            }

            if ((int) kept.size() >= arrangementLimits::maxClipsPerLane)
                break;
            kept.push_back (std::move (c));
        }

        clips = std::move (kept);

        if (automation)
            for (auto& c : clips)
                normalizePoints (c);
    }

    // Bar 1's meter clamped; changes clamped, inside the song limit, sorted
    // by bar, one per bar (the first wins), capped. Runs before anything
    // measured in bars, since the song limit itself depends on it.
    void normalizeMeter (ArrangementState& state)
    {
        state.beatsPerBar = arrangementClampNumerator (state.beatsPerBar);
        state.beatUnit = arrangementClampDenominator (state.beatUnit);

        auto& changes = state.meterChanges;
        changes.erase (std::remove_if (changes.begin(), changes.end(),
                                       [] (const ArrangementMeterChange& m)
                                       { return m.bar < 1 || m.bar >= arrangementLimits::maxSongBars; }),
                       changes.end());
        for (auto& m : changes)
        {
            m.numerator = arrangementClampNumerator (m.numerator);
            m.denominator = arrangementClampDenominator (m.denominator);
        }

        std::stable_sort (changes.begin(), changes.end(),
                          [] (const ArrangementMeterChange& a, const ArrangementMeterChange& b) { return a.bar < b.bar; });

        std::vector<ArrangementMeterChange> unique;
        unique.reserve (changes.size());
        for (auto& m : changes)
            if ((unique.empty() || m.bar > unique.back().bar) && (int) unique.size() < arrangementLimits::maxMeterChanges)
                unique.push_back (m);
        changes = std::move (unique);
    }

    // Tempo points: finite, after beat 0 (beat 0 is the project tempo) and
    // before the song limit, tempos clamped, sorted, unique starts (the
    // first wins), capped.
    void normalizeTempoPoints (std::vector<ArrangementTempoPoint>& points, double maxSongBeats)
    {
        points.erase (std::remove_if (points.begin(), points.end(),
                                      [maxSongBeats] (const ArrangementTempoPoint& p)
                                      {
                                          return ! std::isfinite (p.startBeats) || ! std::isfinite (p.bpm)
                                              || p.startBeats < arrangementMinClipBeats - epsilon
                                              || p.startBeats >= maxSongBeats;
                                      }),
                      points.end());
        for (auto& p : points)
            p.bpm = juce::jlimit (tempoMapLimits::minBpm, tempoMapLimits::maxBpm, p.bpm);

        std::stable_sort (points.begin(), points.end(),
                          [] (const ArrangementTempoPoint& a, const ArrangementTempoPoint& b) { return a.startBeats < b.startBeats; });

        std::vector<ArrangementTempoPoint> unique;
        unique.reserve (points.size());
        for (auto& p : points)
            if ((unique.empty() || p.startBeats > unique.back().startBeats + epsilon)
                && (int) unique.size() < arrangementLimits::maxTempoPoints)
                unique.push_back (p);
        points = std::move (unique);
    }

    void normalizeMarkers (std::vector<ArrangementMarker>& markers, double maxSongBeats)
    {
        markers.erase (std::remove_if (markers.begin(), markers.end(),
                                       [maxSongBeats] (const ArrangementMarker& m)
                                       {
                                           return ! std::isfinite (m.startBeats) || m.startBeats >= maxSongBeats;
                                       }),
                       markers.end());

        for (auto& m : markers)
        {
            m.startBeats = juce::jmax (0.0, m.startBeats);
            m.name = m.name.trim();
            if (m.name.isEmpty())
                m.name = "Marker";
            m.colour = normalizeArrangementColour (m.colour, ArrangementMarker{}.colour);
        }

        std::stable_sort (markers.begin(), markers.end(),
                          [] (const ArrangementMarker& a, const ArrangementMarker& b) { return a.startBeats < b.startBeats; });

        // Unique starts: the first marker at a position wins.
        std::vector<ArrangementMarker> unique;
        unique.reserve (markers.size());
        for (auto& m : markers)
            if ((unique.empty() || m.startBeats > unique.back().startBeats + epsilon)
                && (int) unique.size() < arrangementLimits::maxMarkers)
                unique.push_back (std::move (m));

        markers = std::move (unique);
    }

    // Every clip and marker gets a unique non-zero id; a missing or
    // duplicate one is minted fresh, above every id already in use.
    void normalizeIds (ArrangementState& state)
    {
        ArrangementItemId next = juce::jmax<ArrangementItemId> (1, state.nextId);
        for (const auto& lane : state.lanes)
            for (const auto& c : lane.clips)
                next = juce::jmax (next, c.id + 1);
        for (const auto& m : state.markers)
            next = juce::jmax (next, m.id + 1);
        for (const auto& p : state.tempoPoints)
            next = juce::jmax (next, p.id + 1);
        for (const auto& m : state.meterChanges)
            next = juce::jmax (next, m.id + 1);

        std::set<ArrangementItemId> seen;
        auto fix = [&] (ArrangementItemId& id)
        {
            if (id == 0 || ! seen.insert (id).second)
            {
                id = next++;
                seen.insert (id);
            }
        };

        for (auto& lane : state.lanes)
            for (auto& c : lane.clips)
                fix (c.id);
        for (auto& m : state.markers)
            fix (m.id);
        for (auto& p : state.tempoPoints)
            fix (p.id);
        for (auto& m : state.meterChanges)
            fix (m.id);

        state.nextId = next;
    }
}

void normalizeArrangement (ArrangementState& state, const ArrangementSwitchInputs& switches)
{
    normalizeArrangement (state, ArrangementTargets { switches, {} });
}

void normalizeArrangement (ArrangementState& state, const ArrangementTargets& targets)
{
    const auto& switches = targets.switches;

    normalizeMeter (state);
    const double maxSongBeats = arrangementBeatOfBar (state, arrangementLimits::maxSongBars);

    // Lanes: existing targets only, no duplicates (the first wins), capped.
    {
        std::vector<ArrangementLane> lanes;
        std::set<NodeId> seenSwitches;
        std::set<NodeId> seenAudioLoops;
        std::set<NodeId> seenPianoRolls;
        std::set<std::pair<NodeId, uint32_t>> seenParams;
        int automationCount = 0;
        for (auto& lane : state.lanes)
        {
            if ((int) lanes.size() >= arrangementLimits::maxLanes)
                break;

            if (lane.kind == ArrangementLaneKind::Automation)
            {
                const std::pair<NodeId, uint32_t> key { lane.nodeId, lane.paramId };
                if (targets.automatable.count (key) != 0 && automationCount < arrangementLimits::maxAutomationLanes
                    && seenParams.insert (key).second)
                {
                    ++automationCount;
                    lanes.push_back (std::move (lane));
                }
                continue;
            }

            if (lane.kind == ArrangementLaneKind::AudioLoop)
            {
                // The node owns the clips: the lane only places it.
                lane.paramId = 0;
                lane.clips.clear();
                if (targets.audioLoops.count (lane.nodeId) != 0 && seenAudioLoops.insert (lane.nodeId).second)
                    lanes.push_back (std::move (lane));
                continue;
            }

            if (lane.kind == ArrangementLaneKind::PianoRoll)
            {
                // Same as an Audio Loop lane: the node owns the notes.
                lane.paramId = 0;
                lane.clips.clear();
                if (targets.pianoRolls.count (lane.nodeId) != 0 && seenPianoRolls.insert (lane.nodeId).second)
                    lanes.push_back (std::move (lane));
                continue;
            }

            lane.kind = ArrangementLaneKind::Switch;
            lane.paramId = 0;
            if (switches.count (lane.nodeId) != 0 && seenSwitches.insert (lane.nodeId).second)
                lanes.push_back (std::move (lane));
        }
        state.lanes = std::move (lanes);
    }

    // A height outside the limits clamps; 0 keeps the kind's default.
    // A lane color that is not a hex falls back to the default.
    for (auto& lane : state.lanes)
    {
        if (lane.heightPx != 0)
            lane.heightPx = juce::jlimit (arrangementLimits::minLaneHeightPx, arrangementLimits::maxLaneHeightPx, lane.heightPx);
        lane.colour = normalizeArrangementColour (lane.colour, ArrangementLane{}.colour);
    }

    static const std::vector<PortId> noPorts;
    for (auto& lane : state.lanes)
        if (! lane.isNodePlacement())
            normalizeClips (lane.clips, lane.isAutomation() ? noPorts : switches.at (lane.nodeId), lane.isAutomation(),
                            maxSongBeats);

    normalizeMarkers (state.markers, maxSongBeats);
    normalizeTempoPoints (state.tempoPoints, maxSongBeats);
    normalizeIds (state);

    // A row holding data is always shown: this is also what reveals the
    // rows of a project saved before they could be hidden.
    state.tempoLaneShown = state.tempoLaneShown || ! state.tempoPoints.empty();
    state.meterRowShown = state.meterRowShown || ! state.meterChanges.empty();

    state.snap = juce::jlimit (0, 6, state.snap);

    if (! std::isfinite (state.songEndBeats) || state.songEndBeats < arrangementMinClipBeats)
        state.songEndBeats = 0.0;
    state.songEndBeats = juce::jmin (state.songEndBeats, maxSongBeats);

    // Loop region: 0 end means the whole song. End clamps to the song end,
    // start below end, and a region shorter than one snap step resets to
    // the whole song. No song: Loop is disabled.
    if (state.songEndBeats <= 0.0)
    {
        state.loopEnabled = false;
        state.loopStartBeats = 0.0;
        state.loopEndBeats = 0.0;
        return;
    }

    if (! std::isfinite (state.loopEndBeats) || ! std::isfinite (state.loopStartBeats) || state.loopEndBeats <= 0.0)
    {
        state.loopStartBeats = 0.0;
        state.loopEndBeats = 0.0;
        return;
    }

    state.loopEndBeats = juce::jmin (state.loopEndBeats, state.songEndBeats);
    state.loopStartBeats = juce::jlimit (0.0, state.loopEndBeats, state.loopStartBeats);

    if (state.loopEndBeats - state.loopStartBeats < arrangementSnapBeats (state, state.loopStartBeats) - epsilon)
    {
        state.loopStartBeats = 0.0;
        state.loopEndBeats = 0.0;
    }
}

const ArrangementLane* findArrangementLane (const ArrangementState& state, NodeId nodeId) noexcept
{
    for (const auto& lane : state.lanes)
        if (lane.isSwitch() && lane.nodeId == nodeId)
            return &lane;
    return nullptr;
}

const ArrangementLane* findArrangementAudioLoopLane (const ArrangementState& state, NodeId nodeId) noexcept
{
    for (const auto& lane : state.lanes)
        if (lane.isAudioLoop() && lane.nodeId == nodeId)
            return &lane;
    return nullptr;
}

const ArrangementLane* findArrangementPianoRollLane (const ArrangementState& state, NodeId nodeId) noexcept
{
    for (const auto& lane : state.lanes)
        if (lane.isPianoRoll() && lane.nodeId == nodeId)
            return &lane;
    return nullptr;
}

const ArrangementLane* findArrangementAutomationLane (const ArrangementState& state, NodeId nodeId, uint32_t paramId) noexcept
{
    for (const auto& lane : state.lanes)
        if (lane.isAutomation() && lane.nodeId == nodeId && lane.paramId == paramId)
            return &lane;
    return nullptr;
}

double arrangementSongLengthBeats (const ArrangementState& state) noexcept
{
    return juce::jmax (0.0, state.songEndBeats);
}

std::pair<double, double> arrangementLoopRegion (const ArrangementState& state) noexcept
{
    const double song = arrangementSongLengthBeats (state);
    if (state.loopEndBeats <= 0.0 || state.loopEndBeats <= state.loopStartBeats)
        return { 0.0, song };
    return { state.loopStartBeats, juce::jmin (state.loopEndBeats, song) };
}

std::vector<FlatArrangementSegment> flattenArrangementLane (const ArrangementState& state, NodeId nodeId)
{
    std::vector<FlatArrangementSegment> flat;
    const double songEnd = arrangementSongLengthBeats (state);
    const auto* lane = findArrangementLane (state, nodeId);
    if (lane == nullptr || songEnd <= 0.0)
        return flat;

    auto push = [&flat] (FlatArrangementSegment next)
    {
        if (! flat.empty())
        {
            const auto& prev = flat.back();
            const bool sameNonAuto = prev.kind == next.kind && next.kind != ArrangementSegmentKind::Auto
                                  && (next.kind == ArrangementSegmentKind::Off || prev.inputPort == next.inputPort);
            if (sameNonAuto)
                return;
        }
        flat.push_back (next);
    };

    double cursor = 0.0;
    for (const auto& clip : lane->clips)
    {
        if (clip.startBeats >= songEnd - epsilon)
            break;
        if (clip.endBeats() <= cursor + epsilon)
            continue;   // not normalized yet: overlapped by an earlier clip

        if (clip.startBeats > cursor + epsilon)
            push ({ cursor, ArrangementSegmentKind::Off, 0, 0 });   // the gap before it

        push ({ juce::jmax (cursor, clip.startBeats), clip.kind,
                clip.kind == ArrangementSegmentKind::Input ? clip.inputPort : 0, clip.id });
        cursor = juce::jmin (songEnd, clip.endBeats());
    }

    if (cursor < songEnd - epsilon)
        push ({ cursor, ArrangementSegmentKind::Off, 0, 0 });

    return flat;
}

bool arrangementFitsFlatLimit (const ArrangementState& state)
{
    for (const auto& lane : state.lanes)
        if (lane.isSwitch() && (int) flattenArrangementLane (state, lane.nodeId).size() > arrangementLimits::maxFlatSegments)
            return false;
    return true;
}

std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, NodeId nodeId, double ppq)
{
    const auto* lane = findArrangementLane (state, nodeId);
    if (lane == nullptr)
        return std::nullopt;
    return findArrangementClipAt (state, *lane, ppq);
}

std::optional<ArrangementItemId> findArrangementClipAt (const ArrangementState& state, const ArrangementLane& lane, double ppq)
{
    if (ppq < 0.0 || ppq >= arrangementSongLengthBeats (state))
        return std::nullopt;

    for (const auto& clip : lane.clips)
    {
        if (clip.startBeats > ppq + epsilon)
            break;
        if (ppq < clip.endBeats() - epsilon)
            return clip.id;
    }
    return std::nullopt;
}

AutomationCurve flattenAutomationLane (const ArrangementState& state, const ArrangementLane& lane)
{
    AutomationCurve curve;
    const double songEnd = arrangementSongLengthBeats (state);
    if (songEnd <= 0.0 || ! lane.isAutomation())
        return curve;

    double cursor = 0.0;
    for (const auto& clip : lane.clips)
    {
        if (clip.startBeats >= songEnd - epsilon)
            break;
        if (clip.points.empty() || clip.endBeats() <= cursor + epsilon)
            continue;   // not normalized yet

        AutomationCurveClip flat;
        flat.startPpq = juce::jmax (cursor, clip.startBeats);
        flat.endPpq = juce::jmin (songEnd, clip.endBeats());
        flat.firstPoint = (int) curve.points.size();
        flat.numPoints = (int) clip.points.size();
        for (const auto& p : clip.points)
            curve.points.push_back ({ clip.startBeats + p.offsetBeats, p.value, p.tension });
        curve.clips.push_back (flat);
        cursor = flat.endPpq;
    }
    return curve;
}

} // namespace loom
