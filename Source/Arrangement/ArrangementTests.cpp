#include "ArrangementFlatten.h"
#include "ArrangementJson.h"
#include "../App/ProjectController.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

#include <set>

namespace loom
{

namespace
{
    constexpr auto Input = ArrangementSegmentKind::Input;
    constexpr auto Off = ArrangementSegmentKind::Off;
    constexpr auto Auto = ArrangementSegmentKind::Auto;

    ArrangementClip clip (ArrangementItemId id, double start, double length, ArrangementSegmentKind kind, PortId port = 0)
    {
        ArrangementClip c;
        c.id = id;
        c.startBeats = start;
        c.lengthBeats = length;
        c.kind = kind;
        c.inputPort = port;
        return c;
    }

    ArrangementClip curveClip (ArrangementItemId id, double start, double length, std::vector<ArrangementAutomationPoint> points)
    {
        ArrangementClip c;
        c.id = id;
        c.startBeats = start;
        c.lengthBeats = length;
        c.points = std::move (points);
        return c;
    }

    ArrangementLane automationLane (NodeId node, uint32_t param, std::vector<ArrangementClip> clips)
    {
        ArrangementLane lane;
        lane.kind = ArrangementLaneKind::Automation;
        lane.nodeId = node;
        lane.paramId = param;
        lane.clips = std::move (clips);
        return lane;
    }

    const ParamDescriptor* findParamNamed (const NodeDescriptor* desc, const juce::String& name)
    {
        if (desc != nullptr)
            for (const auto& p : desc->params)
                if (p.name == name)
                    return &p;
        return nullptr;
    }

    ArrangementState song (double endBeats, std::vector<ArrangementLane> lanes = {})
    {
        ArrangementState s;
        s.songEndBeats = endBeats;
        s.lanes = std::move (lanes);
        s.nextId = 100;
        return s;
    }
}

/**
    Arrangement panel: the pure model (normalization, flattening, JSON) and
    its ProjectController / ProjectState integration (one undo step per
    edit, persistence round trip, detach on a live pick).
*/
class ArrangementTests final : public juce::UnitTest
{
public:
    ArrangementTests() : juce::UnitTest ("Arrangement", "Loom") {}

    void runTest() override
    {
        runFlattenTests();
        runNormalizeTests();
        runJsonTest();
        runControllerTests();
        runPersistenceTests();
        runAutomationModelTests();
        runAutomationControllerTests();
        runAudioLoopLaneTests();
        runPianoRollLaneTests();
    }

private:
    void runFlattenTests()
    {
        const ArrangementSwitchInputs switches { { 10, { 1, 2, 3 } } };

        beginTest ("flatten: clips in order, Off in every gap and after the last clip");
        {
            auto s = song (32.0, { { 10, { clip (1, 4, 8, Input, 1), clip (2, 16, 4, Input, 2) } } });
            normalizeArrangement (s, switches);

            expectEquals (arrangementSongLengthBeats (s), 32.0);
            const auto flat = flattenArrangementLane (s, 10);
            expectEquals ((int) flat.size(), 5);
            expect (flat[0].kind == Off);                expectEquals (flat[0].startPpq, 0.0);
            expect (flat[1].kind == Input);              expectEquals (flat[1].startPpq, 4.0);
            expectEquals ((int) flat[1].inputPort, 1);   expectEquals ((int) flat[1].segmentId, 1);
            expect (flat[2].kind == Off);                expectEquals (flat[2].startPpq, 12.0);
            expectEquals ((int) flat[2].segmentId, 0, "a gap has no clip id");
            expect (flat[3].kind == Input);              expectEquals ((int) flat[3].inputPort, 2);
            expect (flat[4].kind == Off);                expectEquals (flat[4].startPpq, 20.0);
        }

        beginTest ("flatten: equal adjacent Input or Off merge, adjacent Auto clips never do");
        {
            auto s = song (16.0, { { 10, { clip (1, 0, 4, Input, 1), clip (2, 4, 4, Input, 1),
                                           clip (3, 8, 2, Off), clip (4, 10, 2, Auto), clip (5, 12, 4, Auto) } } });
            normalizeArrangement (s, switches);
            const auto flat = flattenArrangementLane (s, 10);
            expectEquals ((int) flat.size(), 4, "In1 x2 -> 1, Off, Auto, Auto");
            expect (flat[0].kind == Input && flat[1].kind == Off && flat[2].kind == Auto && flat[3].kind == Auto);
            expectEquals (flat[3].startPpq, 12.0, "the second Auto keeps its own restart point");
        }

    }

    void runNormalizeTests()
    {
        beginTest ("normalize: overlapping clips are trimmed, a clip swallowed whole is removed");
        {
            auto s = song (32.0, { { 10, { clip (2, 6, 4, Off), clip (1, 0, 8, Input, 1), clip (3, 7, 1, Auto) } } });
            normalizeArrangement (s, ArrangementSwitchInputs { { 10, { 1 } } });
            const auto& clips = s.lanes[0].clips;
            expectEquals ((int) clips.size(), 2);
            expectEquals ((int) clips[0].id, 1, "sorted by start");
            expectEquals (clips[1].startBeats, 8.0, "the overlapped part is cut off the later clip");
            expectEquals (clips[1].lengthBeats, 2.0);
        }

        beginTest ("normalize: an Input on a removed port becomes Auto; bad lengths are dropped");
        {
            auto s = song (16.0, { { 10, { clip (1, 4, 4, Input, 3), clip (2, 8, 0.0, Off), clip (3, -2, 2, Off) } } });
            normalizeArrangement (s, ArrangementSwitchInputs { { 10, { 1, 2 } } });
            const auto& clips = s.lanes[0].clips;
            expectEquals ((int) clips.size(), 2, "the zero-length clip is dropped");
            expectEquals (clips[0].startBeats, 0.0, "a negative start is pulled to 0");
            expect (clips[0].kind == Off);
            expect (clips[1].kind == Auto, "the stale In 3 fell back to Auto");
            expectEquals ((int) clips[1].inputPort, 0);
        }

        beginTest ("normalize: the loop region clamps to the song end and resets when shorter than a snap step");
        {
            auto s = song (8.0);
            s.loopEnabled = true;
            s.loopStartBeats = 4.0;
            s.loopEndBeats = 100.0;
            normalizeArrangement (s, ArrangementSwitchInputs {});
            expectEquals (s.loopEndBeats, 8.0);
            expectEquals (s.loopStartBeats, 4.0);

            s.loopStartBeats = 7.0;
            normalizeArrangement (s, ArrangementSwitchInputs {});
            expectEquals (s.loopEndBeats, 0.0, "a one-beat loop is shorter than a 1-bar snap: whole song");
            expectEquals (arrangementLoopRegion (s).second, 8.0);

            ArrangementState noSong;
            noSong.loopEnabled = true;
            normalizeArrangement (noSong, ArrangementSwitchInputs {});
            expect (! noSong.loopEnabled, "no song end: Loop is disabled");
        }
    }

    void runJsonTest()
    {
        beginTest ("JSON round trip keeps every field");
        auto s = song (24.0, { { 10, { clip (3, 2, 4, Input, 2), clip (4, 8, 2, Off) } } });
        s.lanes[0].clips[0].name = "Chorus";
        s.lanes[0].clips[0].colour = "#d946ef";
        s.markers = { { 7, "Intro", "#22c55e", 0.0 } };
        s.loopEnabled = true;
        s.loopStartBeats = 4.0;
        s.loopEndBeats = 12.0;
        s.snap = 2;
        s.nextId = 9;
        s.lanes[0].heightPx = 80;
        s.lanes[0].collapsed = true;
        s.lanes[0].colour = "#123abc";

        const auto back = arrangementFromVar (juce::JSON::parse (juce::JSON::toString (arrangementToVar (s))));
        expectEquals ((int) back.lanes.size(), 1);
        expectEquals ((int) back.lanes[0].nodeId, 10);
        expectEquals ((int) back.lanes[0].clips.size(), 2);
        expectEquals (back.lanes[0].heightPx, 80);
        expect (back.lanes[0].collapsed);
        expectEquals (back.lanes[0].colour, juce::String ("#123abc"), "a custom hex survives");
        const auto& c = back.lanes[0].clips[0];
        expectEquals ((int) c.id, 3);
        expectEquals (c.name, juce::String ("Chorus"));
        expectEquals (c.colour, juce::String ("#d946ef"));
        expectEquals (c.startBeats, 2.0);
        expectEquals (c.lengthBeats, 4.0);
        expectEquals ((int) c.inputPort, 2);
        expect (back.lanes[0].clips[1].kind == Off);
        expectEquals ((int) back.markers.size(), 1);
        expectEquals (back.markers[0].name, juce::String ("Intro"));
        expectEquals (back.markers[0].colour, juce::String ("#22c55e"));
        expectEquals (back.songEndBeats, 24.0);
        expect (back.loopEnabled);
        expectEquals (back.loopEndBeats, 12.0);
        expectEquals (back.snap, 2);
        expectEquals ((int) back.nextId, 9);
    }

    void runControllerTests()
    {
        beginTest ("ProjectController: setArrangement is one undo step; undo and redo restore it");
        {
            ProjectController controller;
            const auto sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });

            expect (controller.setArrangement (song (8.0, { { sw, { clip (1, 0, 4, Input, 1) } } })));
            expectEquals ((int) controller.getArrangement().lanes.size(), 1);

            auto longer = controller.getArrangement();
            longer.lanes[0].clips[0].lengthBeats = 8.0;
            expect (controller.setArrangement (longer));

            controller.undo (44100.0, 512);
            expectEquals (controller.getArrangement().lanes[0].clips[0].lengthBeats, 4.0, "undo restores the previous length");
            expect (controller.getGraphModel().getNodeDescriptor (sw) != nullptr, "an arrangement undo leaves the graph alone");

            controller.redo (44100.0, 512);
            expectEquals (controller.getArrangement().lanes[0].clips[0].lengthBeats, 8.0);

            controller.undo (44100.0, 512);
            controller.undo (44100.0, 512);
            expect (controller.getArrangement().lanes.empty(), "undoing the first edit empties the arrangement");
        }

        beginTest ("ProjectController: setNodeInArrangement adds a lane with one Auto clip, deleting the node removes it, undo brings both back");
        {
            ProjectController controller;
            const auto sw = controller.addNode (NodeKind::AudioSwitch, { 0.0f, 0.0f });

            expect (controller.setNodeInArrangement (sw, true));
            const auto& a = controller.getArrangement();
            expectEquals ((int) a.lanes.size(), 1);
            expectEquals (a.songEndBeats, (double) (defaultArrangementSongBars * arrangementDefaultBeatsPerBar), "no song yet: the default end is set");
            expectEquals ((int) a.lanes[0].clips.size(), 1);
            expect (a.lanes[0].clips[0].kind == Auto);
            expectEquals (a.lanes[0].clips[0].lengthBeats, a.songEndBeats, "the Auto clip covers the whole song");

            const auto gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
            expect (! controller.setNodeInArrangement (gain, true), "only switches can have a lane");

            controller.removeNode (sw);
            expect (controller.getArrangement().lanes.empty(), "deleting the node removes its lane");

            controller.undo (44100.0, 512);
            expect (controller.getGraphModel().getNodeDescriptor (sw) != nullptr);
            expectEquals ((int) controller.getArrangement().lanes.size(), 1, "one undo brings node and lane back");
        }

        beginTest ("ProjectController: a manual pick while playing detaches the lane, while stopped it does not; Stop and Resume reattach");
        {
            ProjectController controller;
            const auto sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });
            controller.setNodeInArrangement (sw, true);

            controller.queueMidiSwitchInput (sw, 2);
            expect (controller.getDetachedArrangementLanes().empty(), "stopped: no detach");

            controller.play();
            controller.queueMidiSwitchInput (sw, 2);
            expect (controller.getDetachedArrangementLanes().count (sw) == 1, "playing: the pick detaches");

            controller.resumeArrangementLane (sw);
            expect (controller.getDetachedArrangementLanes().empty(), "Resume reattaches");

            controller.queueMidiSwitchInput (sw, 1);
            expect (controller.getDetachedArrangementLanes().count (sw) == 1);
            controller.stop();
            expect (controller.getDetachedArrangementLanes().empty(), "Stop reattaches every lane");
        }

        beginTest ("ProjectController: the published lane reaches the live switch processor");
        {
            ProjectController controller;
            const auto sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });
            controller.setArrangement (song (8.0, { { sw, { clip (1, 0, 8, Input, 2) } } }));

            auto* live = dynamic_cast<MidiSwitchOutputProcessor*> (controller.getGraphModel().getLiveProcessor (sw));
            expect (live != nullptr);
            if (live != nullptr)
            {
                auto& transport = controller.getTransportState();
                transport.setSampleRate (44100.0);
                transport.play();
                live->setPlayHead (&transport);
                live->prepareToPlay (44100.0, 512);

                juce::AudioBuffer<float> buffer (0, 512);
                juce::MidiBuffer midi;
                live->processBlock (buffer, midi);
                expectEquals (live->getActiveInput(), (PortId) 2, "the clip's In 2 drives the live node");

                controller.setNodeInArrangement (sw, false);
                expect (controller.getArrangement().lanes.empty());
            }
        }

        beginTest ("ProjectController: Live ignores the arrangement without touching it; Record and Live exclude each other");
        {
            ProjectController controller;
            auto& transport = controller.getTransportState();
            const auto sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });
            const auto loop = controller.addNode (NodeKind::AudioLoop, { 0.0f, 0.0f });
            controller.setArrangement (song (8.0, { { sw, { clip (1, 0, 8, Input, 2) } } }));
            expect (controller.setNodeInArrangement (loop, true));
            auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (loop));
            expect (audioLoop != nullptr && audioLoop->isArrangementMode());
            expect (transport.isSongEndEnabled());
            const auto before = controller.getArrangement();

            controller.play();
            controller.queueMidiSwitchInput (sw, 1);
            expect (controller.getDetachedArrangementLanes().count (sw) == 1);

            controller.setArrangementLive (true);
            expect (controller.isArrangementLive());
            expect (! transport.isSongEndEnabled(), "Live: no song end");
            expect (! transport.isLoopEnabled(), "Live: no loop region");
            expect (audioLoop != nullptr && ! audioLoop->isArrangementMode(), "Live: the Audio Loop loops again");
            expect (controller.getDetachedArrangementLanes().empty(), "Live starts every lane attached");
            expectEquals ((int) controller.getArrangement().lanes.size(), (int) before.lanes.size(), "the arrangement is kept");
            expect (controller.getCurrentArrangementSegments().empty(), "Live: no clip is in effect");

            controller.queueMidiSwitchInput (sw, 2);
            expect (controller.getDetachedArrangementLanes().empty(), "Live: a pick detaches nothing");

            // An arrangement edit's undo never flips Live: it is not undo-tracked.
            auto edited = controller.getArrangement();
            edited.markers = { { 90, "Drop", "#3b82f6", 4.0 } };
            expect (controller.setArrangement (edited));
            controller.undo (44100.0, 512);
            expect (controller.isArrangementLive(), "undo keeps Live");
            expect (! transport.isSongEndEnabled(), "and the rebuilt arrangement stays ignored");

            // Song export renders the arrangement even while Live is on,
            // and hands Live back afterwards without ever changing it.
            controller.stop();
            controller.beginSongExportArrangement();
            expect (controller.isArrangementLive(), "export keeps the saved Live state");
            expect (transport.isSongEndEnabled(), "export: the song end is back");
            expect (audioLoop != nullptr && audioLoop->isArrangementMode(), "export: the Audio Loop follows its lane");
            controller.restoreTransportSongRegion();
            expect (controller.isArrangementLive(), "after export: still Live");
            expect (! transport.isSongEndEnabled(), "after export: Live ignores the arrangement again");
            expect (audioLoop != nullptr && ! audioLoop->isArrangementMode(), "after export: the Audio Loop loops again");

            controller.setArrangementRecord (true);
            expect (controller.isArrangementRecordArmed());
            expect (! controller.isArrangementLive(), "arming Record leaves Live");
            expect (transport.isSongEndEnabled(), "back to the arrangement");
            auto* afterUndo = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (loop));
            expect (afterUndo != nullptr && afterUndo->isArrangementMode());

            controller.setArrangementLive (true);
            expect (! controller.isArrangementRecordArmed(), "going Live disarms Record");
            controller.stop();
        }
    }

    void runPersistenceTests()
    {
        beginTest ("Persistence: an arrangement survives save and load");
        {
            const auto file = juce::File::createTempFile (".loomproj");
            NodeId sw = invalidNodeId;
            {
                ProjectController controller;
                sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });
                auto s = song (16.0, { { sw, { clip (1, 0, 4, Input, 2), clip (2, 8, 4, Off) } } });
                s.lanes[0].clips[0].name = "Verse";
                s.lanes[0].clips[0].colour = "#84cc16";
                s.markers = { { 3, "Intro", "#06b6d4", 0.0 } };
                s.loopEnabled = true;
                s.loopStartBeats = 0.0;
                s.loopEndBeats = 4.0;
                s.lanes[0].heightPx = 64;
                s.lanes[0].collapsed = true;
                s.lanes[0].colour = "#a1b2c3";
                controller.setArrangement (s);
                expect (controller.saveProjectToFile (file));
            }

            ProjectController loaded;
            expect (loaded.loadProjectFromFile (file, 44100.0, 512));
            const auto& a = loaded.getArrangement();
            expectEquals ((int) a.lanes.size(), 1);
            expectEquals ((int) a.lanes[0].nodeId, (int) sw);
            expectEquals ((int) a.lanes[0].clips.size(), 2);
            expectEquals (a.lanes[0].clips[0].name, juce::String ("Verse"));
            expectEquals (a.lanes[0].clips[0].colour, juce::String ("#84cc16"));
            expect (a.lanes[0].clips[1].kind == Off);
            expectEquals (a.lanes[0].clips[1].startBeats, 8.0);
            expectEquals (a.lanes[0].heightPx, 64);
            expect (a.lanes[0].collapsed);
            expectEquals (a.lanes[0].colour, juce::String ("#a1b2c3"));
            expectEquals (a.markers[0].colour, juce::String ("#06b6d4"));
            expectEquals ((int) a.markers.size(), 1);
            expectEquals (a.songEndBeats, 16.0);
            expect (a.loopEnabled);
            expectEquals (a.loopEndBeats, 4.0);
            file.deleteFile();
        }

    }

    void runAutomationModelTests()
    {
        beginTest ("automation curve: a gap has no value, a clip holds its end points, tension 0 is a straight line");
        {
            AutomationCurve curve;
            curve.points = { { 4.0, 0.0f, 0.0f }, { 8.0, 1.0f, 0.0f } };
            curve.clips = { { 2.0, 10.0, 0, 2 } };
            expect (curve.valueAt (1.0) < 0.0f, "before the clip: no value");
            expect (curve.valueAt (10.0) < 0.0f, "the clip end is exclusive");
            expectEquals (curve.valueAt (3.0), 0.0f, "before the first point: its value");
            expectWithinAbsoluteError (curve.valueAt (6.0), 0.5f, 1.0e-6f);
            expectEquals (curve.valueAt (9.0), 1.0f, "after the last point: its value");
        }

        beginTest ("automation curve: the binary-search lookup matches a linear walk across a full painted clip of steps");
        {
            // 256 painted steps, two points each, the most a clip may hold.
            std::vector<AutomationCurvePoint> pts;
            for (int s = 0; s < arrangementLimits::maxPointsPerClip / 2; ++s)
            {
                const float v = (float) ((s * 37) % 101) / 100.0f;
                pts.push_back ({ s * 0.25, v, 0.0f });
                pts.push_back ({ s * 0.25 + 0.24, v, s % 2 == 0 ? 0.5f : 0.0f });
            }
            expectEquals ((int) pts.size(), arrangementLimits::maxPointsPerClip);

            const auto linear = [&pts] (double ppq)
            {
                const int count = (int) pts.size();
                if (ppq <= pts[0].ppq) return pts[0].value;
                if (ppq >= pts[(size_t) count - 1].ppq) return pts[(size_t) count - 1].value;
                int i = 0;
                while (i + 1 < count && pts[(size_t) i + 1].ppq <= ppq)
                    ++i;
                const auto& a = pts[(size_t) i];
                const auto& b = pts[(size_t) i + 1];
                const float t = (float) ((ppq - a.ppq) / (b.ppq - a.ppq));
                return a.value + (b.value - a.value) * automationTensionShape (t, a.tension);
            };

            bool same = true;
            for (double ppq = -0.5; ppq < 65.0; ppq += 0.0125)
                same = same && std::abs (evaluateAutomationPoints (pts.data(), (int) pts.size(), ppq) - linear (ppq)) < 1.0e-6f;
            // Exactly on a point, where ties decide the segment.
            for (const auto& p : pts)
                same = same && std::abs (evaluateAutomationPoints (pts.data(), (int) pts.size(), p.ppq) - linear (p.ppq)) < 1.0e-6f;
            expect (same, "every lookup should match the linear walk it replaced");
        }

        beginTest ("normalize: automation points sorted, clamped, defaulted; switch fields pinned");
        {
            ArrangementTargets targets;
            targets.automatable = { { 5, 1 } };
            auto c = curveClip (1, 0.0, 4.0, { { 3.0, 2.0f, 0.0f }, { -1.0, 0.25f, 5.0f }, { 9.0, -1.0f, 0.0f } });
            c.kind = Input;
            c.inputPort = 3;
            auto s = song (16.0, { automationLane (5, 1, { c, curveClip (2, 8.0, 4.0, {}) }) });
            normalizeArrangement (s, targets);

            const auto& pts = s.lanes[0].clips[0].points;
            expectEquals ((int) pts.size(), 3);
            expectEquals (pts[0].offsetBeats, 0.0);
            expectEquals (pts[0].tension, 1.0f);
            expectEquals (pts[1].value, 1.0f);
            expectEquals (pts[2].offsetBeats, 4.0, "a point past the end clamps to it");
            expectEquals (pts[2].value, 0.0f);
            expect (s.lanes[0].clips[0].kind == Auto && s.lanes[0].clips[0].inputPort == 0);
            expectEquals ((int) s.lanes[0].clips[1].points.size(), 1, "a clip with no point gets one");

            auto again = s;
            normalizeArrangement (again, targets);
            expect (juce::JSON::toString (arrangementToVar (again)) == juce::JSON::toString (arrangementToVar (s)), "idempotent");
        }

        beginTest ("flatten: an automation lane gets absolute points, cut at the song end");
        {
            const auto lane = automationLane (5, 1, { curveClip (1, 2.0, 4.0, { { 0.0, 0.0f, 0.0f }, { 4.0, 1.0f, 0.0f } }),
                                                      curveClip (2, 6.0, 8.0, { { 0.0, 0.5f, 0.0f } }),
                                                      curveClip (3, 12.0, 4.0, { { 0.0, 0.5f, 0.0f } }) });
            const auto s = song (10.0, { lane });
            const auto curve = flattenAutomationLane (s, lane);
            expectEquals ((int) curve.clips.size(), 2, "the clip past the song end is dropped");
            expectEquals (curve.points[1].ppq, 6.0);
            expectEquals (curve.clips[1].endPpq, 10.0, "cut at the song end");
            expectWithinAbsoluteError (curve.valueAt (4.0), 0.5f, 1.0e-6f);

            expect (flattenAutomationLane (song (0.0, { lane }), lane).clips.empty(), "no song: nothing plays");
        }
    }

    void runAutomationControllerTests()
    {
        beginTest ("ProjectController: setParamInArrangement adds a flat lane at the knob value, one undo step");
        {
            ProjectController controller;
            const auto gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
            const auto* param = findParamNamed (controller.getGraphModel().getNodeDescriptor (gain), "Gain");
            expect (param != nullptr);
            if (param == nullptr)
                return;
            const auto paramId = param->id;
            const float fraction = paramValueToFraction (param->defaultValue, param->range, param->logarithmic);

            expect (controller.setParamInArrangement (gain, paramId, true));
            const auto* lane = findArrangementAutomationLane (controller.getArrangement(), gain, paramId);
            expect (lane != nullptr);
            if (lane != nullptr)
            {
                expectEquals ((int) lane->clips.size(), 1);
                expectEquals (lane->clips[0].lengthBeats, controller.getArrangement().songEndBeats);
                expectWithinAbsoluteError (lane->clips[0].points.front().value, fraction, 1.0e-6f);
                expectWithinAbsoluteError (lane->clips[0].points.back().value, fraction, 1.0e-6f);
            }
            expect (! controller.setParamInArrangement (gain, paramId, true), "already in");
            expect (controller.getGraphModel().isAutomationTarget (gain, paramId));

            controller.undo (44100.0, 512);
            expect (controller.getArrangement().lanes.empty(), "undo removes the lane");
            expect (! controller.getGraphModel().isAutomationTarget (gain, paramId));

            controller.redo (44100.0, 512);
            expect (findArrangementAutomationLane (controller.getArrangement(), gain, paramId) != nullptr);

            controller.removeNode (gain);
            expect (controller.getArrangement().lanes.empty(), "deleting the node removes its automation lane");
        }

        beginTest ("Router: the curve drives the param while playing; the knob wins when stopped, detached or in a gap");
        {
            ProjectController controller;
            const auto gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
            const auto* param = findParamNamed (controller.getGraphModel().getNodeDescriptor (gain), "Gain");
            expect (param != nullptr);
            if (param == nullptr)
                return;
            const auto paramId = param->id;
            const auto range = param->range;
            const float knob = param->defaultValue;

            // Full sweep over bar 1, silent gap over bar 2, song of 2 bars.
            expect (controller.setArrangement (song (8.0, { automationLane (gain, paramId, { curveClip (1, 0.0, 4.0,
                                                    { { 0.0, 1.0f, 0.0f }, { 4.0, 1.0f, 0.0f } }) }) })));

            auto& router = controller.getModulationRouter();
            const auto deliverAt = [&router] (bool playing, double ppq)
            {
                AutomationClock clock;
                clock.playing = playing;
                clock.ppq = ppq;
                clock.beatsPerSample = 120.0 / 60.0 / 44100.0;
                clock.numSamples = 64;
                router.deliverBlock (clock);
                router.deliverBlock (clock);   // the first call may only claim the snapshot
            };
            const auto live = [&router, gain, paramId] { return router.tryGetLiveValue (gain, paramId).value_or (-12345.0f); };

            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), range.getEnd(), 1.0e-4f, "inside the clip: the curve's top of range");

            deliverAt (true, 5.0);
            expectWithinAbsoluteError (live(), knob, 1.0e-4f, "in a gap: the knob value");

            deliverAt (false, 1.0);
            expectWithinAbsoluteError (live(), knob, 1.0e-4f, "stopped: the knob value");

            controller.play();
            controller.previewParam (gain, paramId, range.getStart());
            expect (controller.getDetachedAutomationLanes().count ({ gain, paramId }) == 1, "a live knob move detaches");
            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), range.getStart(), 1.0e-4f, "detached: the knob value");

            controller.stop();
            expect (controller.getDetachedAutomationLanes().empty(), "Stop reattaches");
            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), range.getEnd(), 1.0e-4f, "attached again: the curve");

            controller.setParamInArrangement (gain, paramId, false);
            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), range.getStart(), 1.0e-4f, "lane removed: back on the knob value");
        }

        beginTest ("Persistence: an automation lane survives save and load");
        {
            const auto file = juce::File::createTempFile (".loomproj");
            NodeId gain = invalidNodeId;
            uint32_t paramId = 0;
            {
                ProjectController controller;
                gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
                const auto* param = findParamNamed (controller.getGraphModel().getNodeDescriptor (gain), "Gain");
                expect (param != nullptr);
                if (param == nullptr)
                    return;
                paramId = param->id;
                controller.setArrangement (song (8.0, { automationLane (gain, paramId, { curveClip (1, 0.0, 4.0,
                                                        { { 0.0, 0.25f, 0.5f }, { 2.0, 0.75f, 0.0f } }) }) }));
                expect (controller.saveProjectToFile (file));
            }

            ProjectController loaded;
            expect (loaded.loadProjectFromFile (file, 44100.0, 512));
            const auto* lane = findArrangementAutomationLane (loaded.getArrangement(), gain, paramId);
            expect (lane != nullptr);
            if (lane != nullptr)
            {
                expectEquals ((int) lane->clips[0].points.size(), 2);
                expectEquals (lane->clips[0].points[0].tension, 0.5f);
                expectEquals (lane->clips[0].points[1].offsetBeats, 2.0);
            }
            expect (loaded.getGraphModel().isAutomationTarget (gain, paramId), "the loaded lane is live");
            file.deleteFile();
        }
    }

    void runAudioLoopLaneTests()
    {
        auto audioLoopLane = [] (NodeId node, std::vector<ArrangementClip> clips = {})
        {
            ArrangementLane lane;
            lane.kind = ArrangementLaneKind::AudioLoop;
            lane.nodeId = node;
            lane.paramId = 7;
            lane.clips = std::move (clips);
            return lane;
        };

        beginTest ("ProjectController: an AudioLoop joins the arrangement in arrangement mode; removing or undoing leaves it");
        {
            ProjectController controller;
            const auto loop = controller.addNode (NodeKind::AudioLoop, { 0.0f, 0.0f });
            auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (loop));
            expect (live != nullptr);
            if (live == nullptr)
                return;
            expect (! live->isArrangementMode());

            // A clip ending at beat 42 needs 11 bars, more than the default 8.
            AudioLoopTrackDescriptor track;
            AudioLoopClipDescriptor c;
            c.startBeat = 40.0;
            c.lengthBeats = 2.0;
            track.clips.push_back (c);
            expect (controller.setAudioLoopTracks (loop, { track }, 16.0));

            expect (controller.setNodeInArrangement (loop, true));
            const auto& a = controller.getArrangement();
            expectEquals ((int) a.lanes.size(), 1);
            expect (a.lanes[0].isAudioLoop());
            expect (a.lanes[0].clips.empty());
            expectEquals (a.songEndBeats, 44.0, "the song end holds every clip, rounded up to a bar");
            expect (live->isArrangementMode());
            expect (! controller.setNodeInArrangement (loop, true), "already in");

            expect (controller.setNodeInArrangement (loop, false));
            expect (controller.getArrangement().lanes.empty());
            expect (! live->isArrangementMode(), "removing the lane leaves arrangement mode");

            controller.undo (44100.0, 512);
            expect (findArrangementAudioLoopLane (controller.getArrangement(), loop) != nullptr);
            auto* afterUndo = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (loop));
            expect (afterUndo != nullptr && afterUndo->isArrangementMode(), "undo brings the lane and the mode back");

            controller.removeNode (loop);
            expect (controller.getArrangement().lanes.empty(), "deleting the node removes its lane");
        }

        beginTest ("ProjectController: setArrangementAndAudioLoops is one undo step across lanes and Audio Loops");
        {
            ProjectController controller;
            const auto sw = controller.addNode (NodeKind::MidiSwitch, { 0.0f, 0.0f });
            const auto loop = controller.addNode (NodeKind::AudioLoop, { 0.0f, 0.0f });

            AudioLoopTrackDescriptor track;
            AudioLoopClipDescriptor c;
            c.startBeat = 0.0;
            c.lengthBeats = 4.0;
            track.clips.push_back (c);
            expect (controller.setAudioLoopTracks (loop, { track }, 16.0));
            expect (controller.setArrangement (song (16.0, { { sw, { clip (1, 0, 4, Input, 1) } } })));

            // A group move: the switch clip and the audio clip go together.
            auto moved = controller.getArrangement();
            moved.lanes[0].clips[0].startBeats = 8.0;
            auto movedTrack = track;
            movedTrack.clips[0].startBeat = 8.0;
            expect (controller.setArrangementAndAudioLoops (moved, { { loop, { movedTrack }, 16.0 } }));

            const auto clipStart = [&] { return controller.getGraphModel().getNodeDescriptor (loop)->audioLoopTracks[0].clips[0].startBeat; };
            expectEquals (controller.getArrangement().lanes[0].clips[0].startBeats, 8.0);
            expectEquals (clipStart(), 8.0);

            controller.undo (44100.0, 512);
            expectEquals (controller.getArrangement().lanes[0].clips[0].startBeats, 0.0, "one undo restores the lane");
            expectEquals (clipStart(), 0.0, "the same undo restores the Audio Loop");

            controller.redo (44100.0, 512);
            expectEquals (clipStart(), 8.0);
            expectEquals (controller.getArrangement().lanes[0].clips[0].startBeats, 8.0);

            // A bad node refuses the whole edit, the lane included.
            auto refused = controller.getArrangement();
            refused.lanes[0].clips[0].startBeats = 12.0;
            expect (! controller.setArrangementAndAudioLoops (refused, { { sw, {}, 16.0 } }));
            expectEquals (controller.getArrangement().lanes[0].clips[0].startBeats, 8.0, "a refusal changes nothing");
        }
    }

    void runPianoRollLaneTests()
    {
        auto pianoRollLane = [] (NodeId node, std::vector<ArrangementClip> clips = {})
        {
            ArrangementLane lane;
            lane.kind = ArrangementLaneKind::PianoRoll;
            lane.nodeId = node;
            lane.paramId = 7;
            lane.clips = std::move (clips);
            return lane;
        };

        beginTest ("ProjectController: a PianoRoll joins the arrangement in arrangement mode; Live, removing and undo");
        {
            ProjectController controller;
            const auto roll = controller.addNode (NodeKind::PianoRoll, { 0.0f, 0.0f });
            auto* live = dynamic_cast<PianoRollProcessor*> (controller.getGraphModel().getLiveProcessor (roll));
            expect (live != nullptr);
            if (live == nullptr)
                return;
            expect (! live->isArrangementMode());

            // A note ending at beat 42 needs 11 bars, more than the default 8.
            controller.setPianoRollNotes (roll, { { 60, 40.0, 2.0, 1.0f } }, 8.0);

            expect (controller.setNodeInArrangement (roll, true));
            const auto& a = controller.getArrangement();
            expectEquals ((int) a.lanes.size(), 1);
            expect (a.lanes[0].isPianoRoll());
            expect (a.lanes[0].clips.empty());
            expectEquals (a.songEndBeats, 44.0, "the song end holds every note, rounded up to a bar");
            expect (live->isArrangementMode());
            expect (! controller.setNodeInArrangement (roll, true), "already in");

            controller.setArrangementLive (true);
            expect (! live->isArrangementMode(), "Live: the Piano Roll loops again");
            controller.setArrangementLive (false);
            expect (live->isArrangementMode());

            expect (controller.setNodeInArrangement (roll, false));
            expect (controller.getArrangement().lanes.empty());
            expect (! live->isArrangementMode(), "removing the lane leaves arrangement mode");

            controller.undo (44100.0, 512);
            expect (findArrangementPianoRollLane (controller.getArrangement(), roll) != nullptr);
            auto* afterUndo = dynamic_cast<PianoRollProcessor*> (controller.getGraphModel().getLiveProcessor (roll));
            expect (afterUndo != nullptr && afterUndo->isArrangementMode(), "undo brings the lane and the mode back");

            controller.removeNode (roll);
            expect (controller.getArrangement().lanes.empty(), "deleting the node removes its lane");
        }
    }
};

static ArrangementTests arrangementTests;

} // namespace loom
