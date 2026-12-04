#include "ArrangementFlatten.h"
#include "../App/ProjectController.h"
#include "../Graph/ModulationRouter.h"
#include "../Midi/MidiMappingManager.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"

#include <juce_core/juce_core.h>

#include <set>

namespace loom
{

namespace
{
    const ParamDescriptor* recParamNamed (const NodeDescriptor* desc, const juce::String& name)
    {
        if (desc != nullptr)
            for (const auto& p : desc->params)
                if (p.name == name)
                    return &p;
        return nullptr;
    }

    ArrangementState recFlatLaneSong (NodeId node, uint32_t param, double songEnd, double clipEnd, float fraction)
    {
        ArrangementLane lane;
        lane.kind = ArrangementLaneKind::Automation;
        lane.nodeId = node;
        lane.paramId = param;
        ArrangementClip c;
        c.id = 1;
        c.startBeats = 0.0;
        c.lengthBeats = clipEnd;
        c.points = { { 0.0, fraction, 0.0f }, { clipEnd, fraction, 0.0f } };
        lane.clips.push_back (c);

        ArrangementState s;
        s.songEndBeats = songEnd;
        s.lanes.push_back (lane);
        s.nextId = 100;
        return s;
    }
}

/**
    Automation record (the removed spec 2026-11-07-automation-record-design (git history)), the router and controller halves. The pure take writing is
    in ArrangementRecordingTests.cpp.
*/
class AutomationRecordTests final : public juce::UnitTest
{
public:
    AutomationRecordTests() : juce::UnitTest ("AutomationRecord", "Loom") {}

    void runTest() override
    {
        runRouterTests();
        runControllerTests();
        runMidiHookTests();
        runClipsTests (NodeKind::MidiSwitch);
        runClipsTests (NodeKind::AudioSwitch);
    }

private:
    // 120 bpm at 44.1kHz (TransportState's defaults): one beat.
    static constexpr int64_t samplesPerBeat = 22050;

    // Advances a playing transport to `beats`, the way the audio engine does.
    static void advanceTo (ProjectController& c, double beats)
    {
        auto& t = c.getTransportState();
        const auto target = (int64_t) std::llround (beats * (double) samplesPerBeat);
        const auto now = t.getSamplePosition();
        if (target > now)
            t.advance ((int) (target - now));
    }

    struct Knob
    {
        NodeId node = invalidNodeId;
        uint32_t param = 0;
        juce::Range<float> range;
        bool log = false;
        float value = 0.0f;
    };

    Knob gainKnob (ProjectController& c)
    {
        Knob k;
        k.node = c.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        if (const auto* p = recParamNamed (c.getGraphModel().getNodeDescriptor (k.node), "Gain"))
        {
            k.param = p->id;
            k.range = p->range;
            k.log = p->logarithmic;
            k.value = p->defaultValue;
        }
        return k;
    }

    float valueAt (const ProjectController& c, const Knob& k, double ppq)
    {
        const auto* lane = findArrangementAutomationLane (c.getArrangement(), k.node, k.param);
        return lane == nullptr ? -2.0f : flattenAutomationLane (c.getArrangement(), *lane).valueAt (ppq);
    }

    float valueToFraction (const Knob& k, float value) { return paramValueToFraction (value, k.range, k.log); }
    float knobAt (const Knob& k, float fraction) { return paramFractionToValue (fraction, k.range, k.log); }

    void runControllerTests()
    {
        beginTest ("Record: one touch then hold writes a flat tail to Stop; a new lane is flat at the old value, one undo step");
        {
            ProjectController c;
            const auto k = gainKnob (c);
            const float oldFraction = valueToFraction (k, k.value);
            const float touched = 0.8f;

            c.setArrangementRecord (true);
            c.play();
            expect (c.isRecordRunActive());
            expect (! c.getTransportState().isSongEndEnabled(), "no song: the run never auto-stops");
            advanceTo (c, 4.0);
            c.previewParam (k.node, k.param, knobAt (k, touched));
            expect (c.isParamRecording (k.node, k.param), "the first touch latches");

            const auto views = c.collectRecordingTakes();
            expect (views.size() == 1 && views[0].provisional, "a knob with no lane shows a provisional take");

            advanceTo (c, 10.0);
            const auto commits = c.getRecordingCommitCount();
            c.stop();
            expectEquals ((int) c.getRecordingCommitCount(), (int) commits + 1);
            expect (! c.isParamRecording (k.node, k.param));
            expect (c.isArrangementRecordArmed(), "Record stays on across Stop");

            const auto* lane = findArrangementAutomationLane (c.getArrangement(), k.node, k.param);
            expect (lane != nullptr, "the lane was created at commit");
            expectEquals (c.getArrangement().songEndBeats, 32.0, "song end: the bar after the take, at least 8 bars");
            expectWithinAbsoluteError (valueAt (c, k, 2.0), oldFraction, 1.0e-4f, "before the take: the old value");
            expectWithinAbsoluteError (valueAt (c, k, 5.0), touched, 1.0e-4f, "inside the take");
            expectWithinAbsoluteError (valueAt (c, k, 9.9), touched, 1.0e-4f, "the hold runs to the stop position");
            expectWithinAbsoluteError (valueAt (c, k, 12.0), oldFraction, 1.0e-4f, "after the take: the old value again");
            expect (c.getGraphModel().isAutomationTarget (k.node, k.param));

            c.undo (44100.0, 512);
            expect (c.getArrangement().lanes.empty(), "one undo removes the take and the lane it created");
        }

        beginTest ("Record: a loop wrap closes at the loop end, one undo step per pass; the next pass plays the curve");
        {
            ProjectController c;
            const auto k = gainKnob (c);
            expect (c.setParamInArrangement (k.node, k.param, true));
            auto s = c.getArrangement();
            s.loopEnabled = true;
            s.loopStartBeats = 0.0;
            s.loopEndBeats = 8.0;
            expect (c.setArrangement (s));

            auto& t = c.getTransportState();
            const auto wrap = [&]
            {
                const auto before = t.getSamplePosition();
                advanceTo (c, 8.0);
                t.handleBoundaryAfterAdvance (before);
                c.pollArrangementRecording();
            };

            c.setArrangementRecord (true);
            c.play();
            advanceTo (c, 2.0);
            c.previewParam (k.node, k.param, knobAt (k, 0.9f));
            advanceTo (c, 7.0);
            wrap();
            expect (! c.isParamRecording (k.node, k.param), "the wrap released the latch");
            expect (c.getDetachedAutomationLanes().empty());
            expectWithinAbsoluteError (valueAt (c, k, 7.9), 0.9f, 1.0e-4f, "pass 1 held to the loop end");

            // Pass 2: untouched until beat 4, then a new value.
            advanceTo (c, 4.0);
            c.previewParam (k.node, k.param, knobAt (k, 0.1f));
            expect (c.isParamRecording (k.node, k.param), "touched again: latched");
            advanceTo (c, 6.0);
            wrap();

            expectWithinAbsoluteError (valueAt (c, k, 3.0), 0.9f, 1.0e-4f, "pass 1 survives where pass 2 did not touch");
            expectWithinAbsoluteError (valueAt (c, k, 5.0), 0.1f, 1.0e-4f, "pass 2 writes over it");

            c.undo (44100.0, 512);
            expectWithinAbsoluteError (valueAt (c, k, 5.0), 0.9f, 1.0e-4f, "one undo removes pass 2 only");
            c.stop();
        }

        beginTest ("Record: a seek and Record off each close at the current position");
        {
            ProjectController c;
            const auto k = gainKnob (c);
            expect (c.setParamInArrangement (k.node, k.param, true));
            const float base = valueToFraction (k, k.value);

            c.setArrangementRecord (true);
            c.play();
            advanceTo (c, 2.0);
            c.previewParam (k.node, k.param, knobAt (k, 0.9f));
            advanceTo (c, 5.0);
            c.seekTransport (0.0);
            expect (! c.isParamRecording (k.node, k.param), "the seek closed the take");
            expectWithinAbsoluteError (valueAt (c, k, 4.9), 0.9f, 1.0e-4f);
            expectWithinAbsoluteError (valueAt (c, k, 5.5), base, 1.0e-4f, "closed at the position before the seek");

            auto& t = c.getTransportState();
            expect (t.applyPendingSeek());
            advanceTo (c, 10.0);
            c.previewParam (k.node, k.param, knobAt (k, 0.2f));
            advanceTo (c, 12.0);
            c.setArrangementRecord (false);
            expect (! c.isParamRecording (k.node, k.param));
            expectWithinAbsoluteError (valueAt (c, k, 11.0), 0.2f, 1.0e-4f, "punched in");
            expectWithinAbsoluteError (valueAt (c, k, 13.0), base, 1.0e-4f, "punched out at the current position");
            c.stop();
        }

    }

    // Renders the live Clips processor block by block up to `beats`.
    static void renderTo (ProjectController& c, juce::AudioProcessor& live, double beats)
    {
        auto& t = c.getTransportState();
        const auto target = (int64_t) std::llround (beats * (double) samplesPerBeat);
        juce::AudioBuffer<float> buffer (4, 512);
        juce::MidiBuffer midi;
        while (t.getSamplePosition() + 512 <= target)
        {
            buffer.clear();
            midi.clear();
            live.processBlock (buffer, midi);
            t.advance (512);
        }
    }

    void runClipsTests (NodeKind kind)
    {
        const juce::String name = kind == NodeKind::MidiSwitch ? "MIDI Clips" : "Audio Clips";
        const auto queue = [kind] (ProjectController& c, NodeId id, PortId port)
        {
            if (kind == NodeKind::MidiSwitch)
                c.queueMidiSwitchInput (id, port);
            else
                c.queueAudioSwitchInput (id, port);
        };
        const auto reporterOf = [] (juce::AudioProcessor* live) -> SwitchChangeReporter*
        {
            if (auto* m = dynamic_cast<MidiSwitchOutputProcessor*> (live))
                return &m->getChangeReporter();
            if (auto* a = dynamic_cast<AudioSwitchProcessor*> (live))
                return &a->getChangeReporter();
            return nullptr;
        };

        const auto setUp = [] (ProjectController& c, NodeKind k, double& grid, NodeId& id) -> juce::AudioProcessor*
        {
            id = c.addNode (k, { 0.0f, 0.0f });
            grid = 4.0;
            if (const auto* d = c.getGraphModel().getNodeDescriptor (id))
                for (const auto& p : d->params)
                    if (p.id == MidiSwitchOutputProcessor::gridDivisionParamId)
                        grid = p.defaultValue;
            auto* live = c.getGraphModel().getLiveProcessor (id);
            auto& t = c.getTransportState();
            t.setSampleRate (44100.0);
            if (live != nullptr)
            {
                live->setPlayHead (&t);
                live->prepareToPlay (44100.0, 512);
            }
            return live;
        };

        beginTest ("Record " + name + ": a pick latches at the click, a landing lands at its exact ppq, Stop leaves a gap");
        {
            ProjectController c;
            double grid = 4.0;
            NodeId id = invalidNodeId;
            auto* live = setUp (c, kind, grid, id);
            expect (live != nullptr && grid > 0.0);
            if (live == nullptr || grid <= 0.0)
                return;

            c.setArrangementRecord (true);
            c.play();
            renderTo (c, *live, grid * 0.25);
            queue (c, id, 2);
            const auto views = c.collectRecordingTakes();
            expect (views.size() == 1 && ! views[0].automation, "the pick latched a switch take");
            if (! views.empty())
                expectWithinAbsoluteError (views[0].startBeats, grid * 0.25, 0.05, "at the click, not the landing");

            renderTo (c, *live, grid * 1.5);
            queue (c, id, switchStopPortId);
            renderTo (c, *live, grid * 2.5);
            c.stop();

            const auto& a = c.getArrangement();
            const auto* lane = findArrangementLane (a, id);
            expect (lane != nullptr, "the lane was created at commit");
            if (lane == nullptr)
                return;

            const ArrangementClip* landed = nullptr;
            for (const auto& clip : lane->clips)
                if (clip.kind == ArrangementSegmentKind::Input && clip.inputPort == 2)
                    landed = &clip;
            expect (landed != nullptr, "the landing became an Input 2 clip");
            if (landed != nullptr)
            {
                expectWithinAbsoluteError (landed->startBeats, grid, 1.0e-3, "at the landing's own ppq");
                expectWithinAbsoluteError (landed->endBeats(), grid * 2.0, 1.0e-3, "until the Stop landed");
            }
            expect (! findArrangementClipAt (a, id, grid * 2.25).has_value(), "Stop is a gap");
            const auto after = findArrangementClipAt (a, id, grid * 2.75);
            expect (after.has_value(), "the new lane's Auto clip resumes after the take");
            expect (c.getDetachedArrangementLanes().empty());
        }

        beginTest ("Record " + name + ": Mode steps after a pick are recorded");
        {
            ProjectController c;
            double grid = 4.0;
            NodeId id = invalidNodeId;
            auto* live = setUp (c, kind, grid, id);
            if (live == nullptr)
                return;
            if (kind == NodeKind::MidiSwitch)
                c.setMidiSwitchState (id, MidiSwitchMode::Sequence, 1, 1, {}, {});
            else
                c.setAudioSwitchState (id, AudioSwitchMode::Sequence, 1, 1, {}, {});

            c.setArrangementRecord (true);
            c.play();
            renderTo (c, *live, grid * 0.25);
            queue (c, id, 2);   // a pick puts Sequence mode live...
            renderTo (c, *live, grid * 1.25);
            queue (c, id, switchResumeSequencePortId);   // ...resume hands it back
            renderTo (c, *live, grid * 3.5);
            c.stop();

            const auto* lane = findArrangementLane (c.getArrangement(), id);
            expect (lane != nullptr);
            if (lane == nullptr)
                return;
            std::set<PortId> ports;
            for (const auto& clip : lane->clips)
                if (clip.kind == ArrangementSegmentKind::Input && clip.startBeats >= grid - 1.0e-3)
                    ports.insert (clip.inputPort);
            expect (ports.size() >= 2, "the sequence's own steps after the resume were written too");
        }

        beginTest ("Record " + name + ": the queue reports only while a take holds the flag");
        {
            ProjectController c;
            double grid = 4.0;
            NodeId id = invalidNodeId;
            auto* live = setUp (c, kind, grid, id);
            auto* reporter = reporterOf (live);
            expect (reporter != nullptr);
            if (live == nullptr || reporter == nullptr)
                return;

            c.play();   // no run
            renderTo (c, *live, grid * 0.25);
            queue (c, id, 2);
            renderTo (c, *live, grid * 1.5);
            std::vector<SwitchInputChange> changes;
            reporter->drain (changes);
            expect (changes.empty(), "nothing reported outside a take");

            reporter->setEnabled (true);
            queue (c, id, 1);
            renderTo (c, *live, grid * 2.5);
            reporter->drain (changes);
            expectEquals ((int) changes.size(), 1);
            if (! changes.empty())
            {
                expectWithinAbsoluteError (changes[0].ppq, grid * 2.0, 1.0e-3, "sample-exact landing");
                expectEquals (changes[0].port, (PortId) 1);
            }
            c.stop();
        }
    }

    void runMidiHookTests()
    {
        beginTest ("Record: a mapped CC writes the value the router delivers, unipolar, bipolar and logarithmic");
        {
            for (int config = 0; config < 3; ++config)
            {
                ProjectController c;
                Knob k;
                if (config < 2)
                {
                    k = gainKnob (c);
                }
                else
                {
                    k.node = c.addNode (NodeKind::Filter, { 0.0f, 0.0f });
                    if (const auto* d = c.getGraphModel().getNodeDescriptor (k.node))
                        for (const auto& p : d->params)
                            if (p.logarithmic && ! p.stepped)
                            {
                                k.param = p.id;
                                k.range = p.range;
                                k.log = true;
                                k.value = p.defaultValue;
                                break;
                            }
                    expect (k.log, "Filter has a logarithmic knob");
                }

                MidiMapping m;
                m.id = 5;
                m.targetNodeId = k.node;
                m.targetParamId = k.param;
                m.amount = 0.6f;
                m.unipolar = config == 0;
                c.syncMidiModulationRoutes ({ m });

                c.setArrangementRecord (true);
                c.play();
                advanceTo (c, 2.0);
                c.updateMidiMappingSourceValue (m.id, 0.85f, k.node, k.param);
                expect (c.isParamRecording (k.node, k.param), "a CC latches like a mouse drag");
                advanceTo (c, 6.0);
                c.stop();

                // What the router delivers for knob + this CC when no lane drives it.
                const float bipolar = 2.0f * 0.85f - 1.0f;
                const float heard = applyModulationSum (
                    k.value, modulationContribution (bipolar, m.amount, m.unipolar, { -1.0f, 1.0f }, k.range, k.log), k.range, k.log);
                expectWithinAbsoluteError (valueAt (c, k, 4.0), valueToFraction (k, heard), 1.0e-4f);
            }
        }
    }
    void runRouterTests()
    {
        beginTest ("Router: a mapped CC adds nothing on an attached automated param while playing; "
                   "it adds when stopped or detached, and Control edges always add");
        {
            ProjectController controller;
            const auto gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
            const auto* param = recParamNamed (controller.getGraphModel().getNodeDescriptor (gain), "Gain");
            expect (param != nullptr);
            if (param == nullptr)
                return;
            const auto paramId = param->id;
            const auto range = param->range;
            const bool log = param->logarithmic;
            const float knob = param->defaultValue;
            constexpr float curveFraction = 0.25f;
            const float curveValue = paramFractionToValue (curveFraction, range, log);

            expect (controller.setArrangement (recFlatLaneSong (gain, paramId, 8.0, 8.0, curveFraction)));

            MidiMapping mapping;
            mapping.id = 77;
            mapping.targetNodeId = gain;
            mapping.targetParamId = paramId;
            mapping.amount = 0.3f;
            mapping.unipolar = true;
            controller.syncMidiModulationRoutes ({ mapping });

            auto& router = controller.getModulationRouter();
            router.getOrCreateMidiHeldValueCell (mapping.id)->store (1.0f);   // CC at the top, bipolar space
            const float midi = modulationContribution (1.0f, mapping.amount, true, { -1.0f, 1.0f }, range, log);

            const auto deliverAt = [&router] (bool playing, double ppq)
            {
                AutomationClock clock;
                clock.playing = playing;
                clock.ppq = ppq;
                clock.beatsPerSample = 120.0 / 60.0 / 44100.0;
                clock.numSamples = 64;
                router.deliverBlock (clock);
                router.deliverBlock (clock);
            };
            const auto live = [&router, gain, paramId] { return router.tryGetLiveValue (gain, paramId).value_or (-12345.0f); };

            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), curveValue, 1.0e-4f, "attached and playing: the curve alone");

            deliverAt (false, 1.0);
            expectWithinAbsoluteError (live(), applyModulationSum (knob, midi, range, log), 1.0e-4f, "stopped: knob plus CC");

            controller.play();
            controller.resumeAutomationLane (gain, paramId);
            controller.previewParam (gain, paramId, knob);   // a hand detaches the lane
            expect (controller.getDetachedAutomationLanes().count ({ gain, paramId }) == 1);
            deliverAt (true, 1.0);
            expectWithinAbsoluteError (live(), applyModulationSum (knob, midi, range, log), 1.0e-4f, "detached: knob plus CC");
            controller.stop();

            // A Control edge from a Macro still adds on top of the curve.
            const auto macro = controller.addNode (NodeKind::Macro, { 200.0f, 0.0f });
            PortId macroOut = 0;
            if (const auto* md = controller.getGraphModel().getNodeDescriptor (macro))
                for (const auto& port : md->ports)
                    if (port.kind == PortKind::Control && port.direction == PortDirection::Out)
                    {
                        macroOut = port.id;
                        break;
                    }
            const auto controlIn = controller.setControlTarget (gain, paramId, true);
            expect (macroOut != 0 && controlIn.has_value());
            if (macroOut == 0 || ! controlIn.has_value())
                return;
            const auto edge = controller.connectEdge (macro, macroOut, gain, controlIn->id);
            expect (edge != invalidEdgeId);
            controller.setEdgeAmount (edge, 0.2f);

            auto* source = router.getOrCreateSourceValueCell (macro, macroOut);
            source->samples[0] = 1.0f;
            source->numSamples = 1;
            const float edgeAdd = modulationContribution (1.0f, 0.2f, false, { -1.0f, 1.0f }, range, log);

            deliverAt (true, 1.0);
            const float base = log ? curveFraction : curveValue;
            const float expected = log ? paramFractionToValue (base + edgeAdd, range, true) : range.clipValue (base + edgeAdd);
            expectWithinAbsoluteError (live(), expected, 1.0e-4f, "attached and playing: the curve plus the Control edge, no CC");
        }
    }
};

static AutomationRecordTests automationRecordTests;

} // namespace loom
