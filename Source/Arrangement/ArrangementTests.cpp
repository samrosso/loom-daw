#include "ArrangementFlatten.h"
#include "ArrangementJson.h"
#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/ParameterizedNode.h"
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

/** Arrangement model, JSON, and controller and persistence integration. */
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

        beginTest ("automation curve: the walked evaluation equals valueAt for monotone positions");
        {
            AutomationCurve curve;
            curve.points = { { 1.0, 0.1f, 0.0f }, { 2.0, 0.9f, 0.5f }, { 2.0, 0.2f, -0.8f }, { 3.5, 0.7f, 0.0005f },
                             { 5.0, 0.0f, 1.0f }, { 8.0, 0.5f, -0.3f }, { 9.0, 1.0f, 0.0f }, { 12.0, 0.4f, 0.2f } };
            curve.clips = { { 0.5, 6.0, 0, 5 }, { 7.0, 10.0, 5, 2 }, { 11.0, 14.0, 7, 1 } };

            juce::Random rng (1234);
            AutomationCurve::Cursor cursor;
            double ppq = -1.0;
            int mismatches = 0;
            for (int i = 0; i < 10000; ++i)
            {
                ppq += rng.nextDouble() * 0.003;
                if (curve.valueAtWalked (ppq, cursor) != curve.valueAt (ppq))
                    ++mismatches;
            }
            expectEquals (mismatches, 0);
            expectEquals (curve.valueAtWalked (2.5, cursor), curve.valueAt (2.5), "a backward step still resolves");
        }

        beginTest ("Router: a target without a ramp ends on the same value as the ramp path");
        {
            struct Probe final : public ParameterizedNode
            {
                explicit Probe (bool ramps) : wants (ramps) {}
                void setParamValue (uint32_t, float v) override { last = v; }
                void setParamValueRamp (uint32_t id, const float* v, int n) override
                {
                    if (wants)
                        last = v[n - 1];
                    else
                        ParameterizedNode::setParamValueRamp (id, v, n);
                }
                bool wantsRamp (uint32_t) const override { return wants; }
                bool wants;
                float last = -1.0e9f;
            };

            auto curve = std::make_shared<AutomationCurve>();
            curve->points = { { 0.0, 0.2f, 0.4f }, { 1.0, 0.9f, -0.6f }, { 2.0, 0.3f, 0.0f } };
            curve->clips = { { 0.0, 2.0, 0, 3 } };

            auto longSource = std::make_unique<SourceValueBlock>();
            auto shortSource = std::make_unique<SourceValueBlock>();
            longSource->numSamples = 64;
            shortSource->numSamples = 48;
            shortSource->extrapolate = false;

            for (const bool logarithmic : { false, true })
            {
                for (const bool lane : { false, true })
                {
                    auto router = std::make_unique<ModulationRouter>();
                    Probe ramp (true), fast (false);
                    std::atomic<float> base { logarithmic ? 1000.0f : 0.5f }, liveRamp { 0.0f }, liveFast { 0.0f };
                    const juce::Range<float> range = logarithmic ? juce::Range<float> { 20.0f, 20000.0f }
                                                                 : juce::Range<float> { -12.0f, 6.0f };

                    ModulationSnapshot snap;
                    for (auto* probe : { &ramp, &fast })
                    {
                        auto& live = probe == &ramp ? liveRamp : liveFast;
                        ResolvedParamTarget target { probe, 3, nullptr, probe->wants };
                        for (int k = 0; k < 2; ++k)
                        {
                            auto& r = snap.routes[(size_t) snap.count++];
                            r.target = target;
                            r.sourceValue = k == 0 ? longSource.get() : shortSource.get();
                            r.baseValue = &base;
                            r.liveValue = &live;
                            r.amount = k == 0 ? 0.6f : -0.35f;
                            r.unipolar = k == 1;
                            r.targetRange = range;
                            r.logarithmic = logarithmic;
                        }
                        if (lane)
                        {
                            auto& a = snap.automations[(size_t) snap.automationCount++];
                            a.target = target;
                            a.baseValue = &base;
                            a.liveValue = &live;
                            a.targetRange = range;
                            a.logarithmic = logarithmic;
                            a.curve = curve;
                        }
                    }
                    router->publish (std::move (snap));

                    for (int block = 0; block < 3; ++block)
                    {
                        for (int s = 0; s < 64; ++s)
                        {
                            longSource->samples[(size_t) s] = std::sin (0.1f * (float) s + (float) block);
                            shortSource->samples[(size_t) s] = 0.5f * std::sin (0.23f * (float) s + 0.7f * (float) block);
                        }

                        AutomationClock clock;
                        clock.playing = true;
                        clock.ppq = 0.3 + 0.1 * block;
                        clock.beatsPerSample = 0.0007;
                        clock.numSamples = 64;
                        router->deliverBlock (clock);

                        expect (ramp.last > -1.0e8f && fast.last > -1.0e8f, "both targets were written");
                        expectEquals (fast.last, ramp.last);
                        expectEquals (liveFast.load(), liveRamp.load());
                    }
                }
            }
        }
    }

    void runAutomationControllerTests()
    {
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

            // Sweep in bar 1, silent gap in bar 2.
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

        beginTest ("Router: a stepped param's lane snaps to whole steps");
        {
            ProjectController controller;
            const auto mixer = controller.addNode (NodeKind::Mixer, { 0.0f, 0.0f });
            const auto* mute = findParamNamed (controller.getGraphModel().getNodeDescriptor (mixer), "Mute 1");
            expect (mute != nullptr && mute->stepped);
            if (mute == nullptr)
                return;
            const auto muteId = mute->id;
            expect (controller.setParamInArrangement (mixer, muteId, true), "a stepped param can join the arrangement");

            // Beat 1 sits at 0.4, beat 3 at 0.6.
            expect (controller.setArrangement (song (4.0, { automationLane (mixer, muteId, { curveClip (1, 0.0, 4.0,
                                                    { { 0.0, 0.3f, 0.0f }, { 4.0, 0.7f, 0.0f } }) }) })));

            auto& router = controller.getModulationRouter();
            const auto liveAt = [&router, mixer, muteId] (double ppq)
            {
                AutomationClock clock;
                clock.playing = true;
                clock.ppq = ppq;
                clock.beatsPerSample = 120.0 / 60.0 / 44100.0;
                clock.numSamples = 64;
                router.deliverBlock (clock);
                router.deliverBlock (clock);
                return router.tryGetLiveValue (mixer, muteId).value_or (-1.0f);
            };

            expectEquals (liveAt (1.0), 0.0f, "below half a step: off");
            expectEquals (liveAt (3.0), 1.0f, "above half a step: on");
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

            // Ends at beat 42: needs 11 bars, not 8.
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

            // Ends at beat 42: needs 11 bars, not 8.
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
