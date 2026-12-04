#include "ArrangementFlatten.h"
#include "ArrangementRecording.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    ArrangementLane recAutomationLane (NodeId node, uint32_t param, std::vector<ArrangementClip> clips)
    {
        ArrangementLane lane;
        lane.kind = ArrangementLaneKind::Automation;
        lane.nodeId = node;
        lane.paramId = param;
        lane.colour = "#22c55e";
        lane.clips = std::move (clips);
        return lane;
    }

    ArrangementLane recSwitchLane (NodeId node, std::vector<ArrangementClip> clips)
    {
        ArrangementLane lane;
        lane.nodeId = node;
        lane.colour = "#f97316";
        lane.clips = std::move (clips);
        return lane;
    }

    ArrangementClip recCurveClip (ArrangementItemId id, double start, double length, std::vector<ArrangementAutomationPoint> points)
    {
        ArrangementClip c;
        c.id = id;
        c.startBeats = start;
        c.lengthBeats = length;
        c.points = std::move (points);
        return c;
    }

    ArrangementClip recSwitchClip (ArrangementItemId id, double start, double length, ArrangementSegmentKind kind, PortId port = 0)
    {
        ArrangementClip c;
        c.id = id;
        c.startBeats = start;
        c.lengthBeats = length;
        c.kind = kind;
        c.inputPort = port;
        return c;
    }

    ArrangementState recSong (double end, std::vector<ArrangementLane> lanes)
    {
        ArrangementState s;
        s.songEndBeats = end;
        s.lanes = std::move (lanes);
        s.nextId = 100;
        return s;
    }

    // The value a lane's flattened curve gives at `ppq`, as the audio side reads it.
    float laneValueAt (const ArrangementState& s, NodeId node, uint32_t param, double ppq)
    {
        const auto* lane = findArrangementAutomationLane (s, node, param);
        return lane == nullptr ? -2.0f : flattenAutomationLane (s, *lane).valueAt (ppq);
    }
}

/**
    Automation record, the pure half: writing a closed take into a lane
    (ArrangementRecording). The ProjectController half lives in
    AutomationRecordTests.cpp.
*/
class ArrangementRecordingTests final : public juce::UnitTest
{
public:
    ArrangementRecordingTests() : juce::UnitTest ("ArrangementRecording", "Loom") {}

    void runTest() override
    {
        runThinTests();
        runAutomationTakeTests();
        runSwitchTakeTests();
    }

private:
    void runThinTests()
    {
        beginTest ("thin: a ramp keeps its ends, a flat run drops to two points");
        {
            std::vector<AutomationTakePoint> ramp;
            for (int i = 0; i <= 100; ++i)
                ramp.push_back ({ i * 0.04, i / 100.0f });
            const auto thinRamp = thinAutomationTakePoints (ramp, automationTakeThinTolerance, 512);
            expectEquals ((int) thinRamp.size(), 2, "a straight ramp is two points");
            expectEquals (thinRamp.front().first, 0.0);
            expectEquals (thinRamp.back().second, 1.0f);

            std::vector<AutomationTakePoint> flat;
            for (int i = 0; i <= 100; ++i)
                flat.push_back ({ i * 0.04, 0.3f });
            expectEquals ((int) thinAutomationTakePoints (flat, automationTakeThinTolerance, 512).size(), 2);

            // Ramp up, hold, ramp down: four corners.
            std::vector<AutomationTakePoint> shape;
            for (int i = 0; i <= 30; ++i)
                shape.push_back ({ i * 0.1, i / 30.0f });
            for (int i = 31; i <= 60; ++i)
                shape.push_back ({ i * 0.1, 1.0f });
            for (int i = 61; i <= 90; ++i)
                shape.push_back ({ i * 0.1, 1.0f - (i - 60) / 30.0f });
            expectEquals ((int) thinAutomationTakePoints (shape, automationTakeThinTolerance, 512).size(), 4);
        }
    }

    void runAutomationTakeTests()
    {
        constexpr NodeId node = 5;
        constexpr uint32_t param = 2;

        beginTest ("automation take: neighbours are cut with their curves kept in place");
        {
            // A ramp 0..1 over [0, 16), a take over [4, 8).
            auto s = recSong (32.0, { recAutomationLane (node, param, { recCurveClip (1, 0.0, 16.0,
                                         { { 0.0, 0.0f, 0.0f }, { 16.0, 1.0f, 0.0f } }) }) });
            const auto before2 = laneValueAt (s, node, param, 2.0);
            const auto before12 = laneValueAt (s, node, param, 12.0);
            expect (applyAutomationTake (s, node, param, 4.0, 8.0, { { 4.0, 0.9f }, { 6.0, 0.1f } })
                    == ArrangementTakeResult::written);
            normalizeArrangement (s, ArrangementTargets { {}, { { node, param } } });

            const auto* lane = findArrangementAutomationLane (s, node, param);
            expect (lane != nullptr);
            if (lane == nullptr)
                return;
            expectEquals ((int) lane->clips.size(), 3, "a take inside one clip leaves three clips");
            expectEquals (lane->clips[0].endBeats(), 4.0);
            expectEquals (lane->clips[1].startBeats, 4.0);
            expectEquals (lane->clips[2].startBeats, 8.0);
            expectEquals (lane->clips[2].endBeats(), 16.0);
            expect (lane->clips[2].id != lane->clips[0].id && lane->clips[1].id != lane->clips[0].id, "fresh ids");
            expectWithinAbsoluteError (laneValueAt (s, node, param, 2.0), before2, 1.0e-5f);
            expectWithinAbsoluteError (laneValueAt (s, node, param, 12.0), before12, 1.0e-5f);
            expectWithinAbsoluteError (laneValueAt (s, node, param, 8.0), 0.5f, 1.0e-5f);
            expectWithinAbsoluteError (laneValueAt (s, node, param, 5.0), 0.5f, 1.0e-5f);
        }

        beginTest ("automation take: too short drops silently, a full lane refuses, no lane refuses");
        {
            auto s = recSong (32.0, { recAutomationLane (node, param, {}) });
            const auto copy = s;
            expect (applyAutomationTake (s, node, param, 4.0, 4.0 + arrangementMinClipBeats / 2.0, { { 4.0, 0.5f } })
                    == ArrangementTakeResult::tooShort);
            expect (s.lanes[0].clips.empty());

            expect (applyAutomationTake (s, node, param + 1, 4.0, 8.0, { { 4.0, 0.5f } }) == ArrangementTakeResult::noLane);

            std::vector<ArrangementClip> many;
            for (int i = 0; i < arrangementLimits::maxClipsPerLane; ++i)
                many.push_back (recCurveClip ((ArrangementItemId) (i + 1), i * 1.0, 0.5, { { 0.0, 0.5f, 0.0f } }));
            auto full = recSong (1000.0, { recAutomationLane (node, param, many) });
            full.nextId = 1000;
            expect (applyAutomationTake (full, node, param, 300.0, 301.0, { { 300.0, 0.5f } })
                    == ArrangementTakeResult::tooManyClips);
            expectEquals ((int) full.lanes[0].clips.size(), arrangementLimits::maxClipsPerLane, "unchanged");
            juce::ignoreUnused (copy);
        }
    }

    void runSwitchTakeTests()
    {
        constexpr NodeId node = 7;

        beginTest ("switch take: changes become Input clips, equal neighbours merge, Stop leaves a gap");
        {
            auto s = recSong (32.0, { recSwitchLane (node, { recSwitchClip (1, 0.0, 32.0, ArrangementSegmentKind::Auto) }) });
            const std::vector<SwitchTakeChange> changes {
                { 4.0, 1 }, { 6.0, 1 }, { 8.0, 2 }, { 10.0, switchStopPortId }, { 12.0, 3 } };
            expect (applySwitchTake (s, node, 4.0, 16.0, changes) == ArrangementTakeResult::written);

            const auto* lane = findArrangementLane (s, node);
            expect (lane != nullptr);
            if (lane == nullptr)
                return;
            // Auto [0,4), In1 [4,8), In2 [8,10), gap [10,12), In3 [12,16), Auto [16,32)
            expectEquals ((int) lane->clips.size(), 5);
            if (lane->clips.size() != 5)
                return;
            expect (lane->clips[0].kind == ArrangementSegmentKind::Auto && lane->clips[0].endBeats() == 4.0);
            expect (lane->clips[1].kind == ArrangementSegmentKind::Input && lane->clips[1].inputPort == 1);
            expectEquals (lane->clips[1].lengthBeats, 4.0, "merged");
            expect (lane->clips[2].inputPort == 2 && lane->clips[2].endBeats() == 10.0);
            expectEquals (lane->clips[3].startBeats, 12.0, "Stop is a gap");
            expect (lane->clips[3].inputPort == 3 && lane->clips[3].endBeats() == 16.0);
            expect (lane->clips[4].kind == ArrangementSegmentKind::Auto && lane->clips[4].startBeats == 16.0);
            expect (lane->clips[1].name.isEmpty(), "the panel shows the input name");
            expectEquals (lane->clips[1].colour, lane->colour);
        }
    }
};

static ArrangementRecordingTests arrangementRecordingTests;

} // namespace loom
