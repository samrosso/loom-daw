#include "../Nodes/FeedbackDelayProcessor.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "GraphModel.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"
#include "../Nodes/CompressorProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/LfoProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/MidiSplitterProcessor.h"
#include "../Nodes/ModulatableParam.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/SequencerProcessor.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>
#include <cmath>
#include <thread>

namespace loom
{
namespace
{
    NodeDescriptor makeGainNode (NodeId id, float x = 100.0f, float y = 100.0f)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Gain;
        d.canvasPosition = { x, y };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        d.params.push_back ({ 1, "Gain", 0.8f, { 0.0f, 1.0f }, true });
        return d;
    }

    // makeGainNode with a custom range and log flag.
    // The router only reads descriptor range and flag.
    NodeDescriptor makeGainNodeWithParam (NodeId id, juce::Range<float> range, bool logarithmic)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Gain;
        d.canvasPosition = { 100.0f, 100.0f };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        ParamDescriptor p { 1, "Gain", range.getStart(), range, true };
        p.logarithmic = logarithmic;
        d.params.push_back (p);
        return d;
    }

    NodeDescriptor makeInputNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Input;
        d.canvasPosition = { 0.0f, 200.0f };
        d.ports.push_back ({ 1, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        return d;
    }

    NodeDescriptor makeOutputNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Output;
        d.canvasPosition = { 800.0f, 200.0f };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        return d;
    }

    // Port ids match buildDescriptor's FeedbackDelay case.
    NodeDescriptor makeFeedbackDelayNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::FeedbackDelay;
        d.canvasPosition = { 400.0f, 400.0f };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        return d;
    }

    // Port ids match buildDescriptor's Resampler case.
    NodeDescriptor makeResamplerNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Resampler;
        d.canvasPosition = { 400.0f, 500.0f };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        d.ports.push_back ({ 3, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
        return d;
    }

    // Ids match buildDescriptor's Lfo case.
    NodeDescriptor makeLfoNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Lfo;
        d.canvasPosition = { 0.0f, 400.0f };
        d.ports.push_back ({ 1, "Mod Out", PortKind::Control, PortDirection::Out, 0 });
        d.ports.push_back ({ 2, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
        d.params.push_back ({ LfoProcessor::rateHzParamId, "Rate", 6.0f, { 0.01f, 20.0f }, true });
        d.params.push_back ({ LfoProcessor::waveformParamId, "Waveform", 0.0f, { 0.0f, 4.0f }, true, std::nullopt, true });
        d.params.push_back ({ LfoProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
        d.params.push_back ({ LfoProcessor::syncDivisionParamId, "Rate", 1.0f, { 0.25f, 64.0f }, true, std::nullopt, false });
        return d;
    }

    // ProjectState convention: GraphModel assigns the id first.
    EdgeId connectBoth (GraphModel& model, ProjectState& state,
                        NodeId from, PortId fromPort, NodeId to, PortId toPort)
    {
        const auto id = model.connect (from, fromPort, to, toPort);
        if (id != invalidEdgeId)
            state.connect (id, from, fromPort, to, toPort);
        return id;
    }

    // Plugin stub recording note-on pitches.
    // Needed because Midi connections require acceptsMidi().
    class MidiRecordingPlugin final : public juce::AudioPluginInstance
    {
    public:
        MidiRecordingPlugin() : juce::AudioPluginInstance (BusesProperties()) {}

        const juce::String getName() const override { return "MidiRecordingPlugin"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return true; }
        bool producesMidi() const override { return false; }
        bool isMidiEffect() const override { return true; }
        double getTailLengthSeconds() const override { return 0.0; }

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer& midi) override
        {
            for (const auto metadata : midi)
            {
                const auto msg = metadata.getMessage();
                if (msg.isNoteOn())
                    receivedPitches.push_back (msg.getNoteNumber());
                // MidiSwitch tests need forced note-offs too.
                else if (msg.isNoteOff())
                    receivedNoteOffPitches.push_back (msg.getNoteNumber());
            }
        }
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

        std::vector<int> receivedPitches;
        std::vector<int> receivedNoteOffPitches;
    };

    // Sends one note-on of `pitch` every block.
    class NoteSourcePlugin final : public juce::AudioPluginInstance
    {
    public:
        explicit NoteSourcePlugin (int p) : juce::AudioPluginInstance (BusesProperties()), pitch (p) {}

        const juce::String getName() const override { return "NoteSourcePlugin"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return true; }
        bool isMidiEffect() const override { return true; }
        double getTailLengthSeconds() const override { return 0.0; }

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer& midi) override
        {
            midi.clear();
            midi.addEvent (juce::MidiMessage::noteOn (1, pitch, (juce::uint8) 100), 0);
        }
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

    private:
        int pitch;
    };

    // Audio stubs proving signal crosses Group boundaries.
    class ConstantAudioSource final : public juce::AudioPluginInstance
    {
    public:
        explicit ConstantAudioSource (float valueIn)
            : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())),
              value (valueIn)
        {
        }

        const juce::String getName() const override { return "ConstantAudioSource"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        double getTailLengthSeconds() const override { return 0.0; }

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int i = 0; i < buffer.getNumSamples(); ++i)
                    buffer.setSample (ch, i, value);
        }
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

    private:
        float value;
    };

    class AudioCaptureSink final : public juce::AudioPluginInstance
    {
    public:
        AudioCaptureSink()
            : juce::AudioPluginInstance (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo()))
        {
        }

        const juce::String getName() const override { return "AudioCaptureSink"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        double getTailLengthSeconds() const override { return 0.0; }

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            lastSamples.clear();
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                lastSamples.push_back (buffer.getNumSamples() > 0 ? buffer.getSample (ch, 0) : 0.0f);
        }
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

        std::vector<float> lastSamples;
    };

    class SingleParamPlugin final : public juce::AudioPluginInstance
    {
    public:
        SingleParamPlugin() : juce::AudioPluginInstance (BusesProperties())
        {
            addHostedParameter (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { "level", 1 }, "Level", juce::NormalisableRange<float> (0.0f, 1.0f), 0.0f));
        }

        const juce::String getName() const override { return "SingleParamPlugin"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        double getTailLengthSeconds() const override { return 0.0; }

        void prepareToPlay (double, int) override {}
        void releaseResources() override {}
        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}
    };
}

class GraphModelTests final : public juce::UnitTest
{
public:
    GraphModelTests() : juce::UnitTest ("GraphModel", "Loom") {}

    void runTest() override
    {
        beginTest ("a MIDI route does not shorten another source's ramp");
        {
            struct RampSpy final : ParameterizedNode
            {
                void setParamValue (uint32_t, float) override {}
                void setParamValueRamp (uint32_t, const float*, int numSamples) override { rampLength = numSamples; }
                int rampLength = 0;
            };

            RampSpy spy;
            ModulationRouter modRouter;
            auto* source = modRouter.getOrCreateSourceValueCell (1, 1);
            source->numSamples = 64;
            for (int i = 0; i < 64; ++i)
                source->samples[(size_t) i] = (float) i / 64.0f;

            ModulationRoute cable;
            cable.target = { &spy, 1, nullptr, true };
            cable.sourceValue = source;
            cable.baseValue = modRouter.getOrCreateBaseValueCell (2, 1);
            cable.targetRange = { 0.0f, 1.0f };
            cable.amount = 1.0f;

            auto midi = cable;
            midi.midiSourceValueBlockForRefresh = modRouter.getOrCreateMidiSourceValueBlock (1);
            midi.sourceValue = midi.midiSourceValueBlockForRefresh;
            midi.midiHeldValue = modRouter.getOrCreateMidiHeldValueCell (1);

            ModulationSnapshot snapshot;
            snapshot.routes[0] = cable;
            snapshot.routes[1] = midi;
            snapshot.count = 2;
            modRouter.publish (std::move (snapshot));
            modRouter.deliverBlock();

            expectEquals (spy.rampLength, 64);
        }

        beginTest ("removeNode drops the node and any edges touching it");
        runRemoveNodeTest();

        beginTest ("connect validates node existence, port existence, direction, and kind");
        runConnectValidationTest();

        beginTest ("connect rejects a cycle with no FeedbackDelay node in it (§4.2)");
        runCycleRejectedWithoutFeedbackDelayTest();

        beginTest ("connect accepts the same cycle once a FeedbackDelay node is part of it (§4.2)");
        runCycleAcceptedWithFeedbackDelayTest();

        beginTest ("a second loop that bypasses the FeedbackDelay in the same component is still rejected");
        runCycleBypassingFeedbackDelayRejectedTest();

        beginTest ("a Control edge back into a node's own audio source is no cycle, on connect or on load");
        runControlEdgeIsNoCycleTest();

        beginTest ("addLiveResamplerNode creates two live graph nodes; removeNode drops both");
        runResamplerLiveNodeLifecycleTest();

        beginTest ("saveFrom / loadInto round-trip preserves nodes, params, and edge ids exactly");
        runSaveLoadRoundTripTest();

        beginTest ("undo/redo round-trips restore the prior GraphModel state exactly");
        runUndoRedoTest();

        beginTest ("disconnecting the edge feeding a MidiSwitch's active input force-releases its still-sounding note; disconnecting an inactive input's edge does not");
        runMidiSwitchDisconnectActiveInputForceReleasesTest();

        beginTest ("an audio edge's level tap is queryable and is inserted/removed exactly once per connect/disconnect/removeNode");
        runEdgeLevelTapLifecycleTest();

        beginTest ("setControlTarget adds/removes a Control port, rejects stepped/unknown/duplicate targets");
        runSetControlTargetTest();

        beginTest ("a Control edge from an LFO actually sweeps the target's live parameter, via ModulationRouter");
        runModulationRoutingTest();

        beginTest ("ModulationRouter::deliverBlock survives concurrent topology churn on another thread");
        runModulationConcurrencyStressTest();

        beginTest ("real audio crosses a Group's boundary redirect end-to-end (source -> Group.In -> GroupInput -> member -> GroupOutput -> Group.Out -> sink)");
        runGroupBoundaryAudioTest();

        beginTest ("a live cycle through a Group's boundary redirect is still rejected by the ordinary metadata-level Tarjan check");
        runGroupBoundaryCycleRejectedTest();

        beginTest ("Group cycle checks follow inner paths and tunnels across the boundary");
        runGroupInnerPathCycleTest();

        beginTest ("A MIDI mapping on a Group mirror knob modulates the member param");
        runMidiMappingOnGroupMirrorTest();

        beginTest ("modulation reaches a plugin processor that arrives late or gets replaced");
        runModulationFollowsPluginProcessorTest();

        beginTest ("Each Group MIDI port carries only its own notes, in and out");
        runGroupMidiPortsStaySeparateTest();

        beginTest ("An illegal cycle in a hand-corrupted project is rejected on batch restore");
        runIllegalCycleRejectedOnBatchRestoreTest();
    }

private:
    void runRemoveNodeTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1, 0, 0));
        model.addNode (makeGainNode (2, 200, 0));
        const auto edgeId = model.connect (1, 2, 2, 1); // node 1 out -> node 2 in.

        expect (edgeId != invalidEdgeId, "connect should succeed for a valid audio-to-audio edge");
        expect (model.containsEdge (edgeId), "edge should exist before removal");

        model.removeNode (1);

        expect (! model.containsNode (1), "removed node should be gone");
        expect (model.containsNode (2), "unrelated node should remain");
        expect (! model.containsEdge (edgeId), "edge touching the removed node should also be gone");
    }

    void runConnectValidationTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeGainNode (2));

        expect (model.connect (1, 2, 99, 1) == invalidEdgeId, "connecting to an unknown node should fail");
        expect (model.connect (1, 1, 2, 2) == invalidEdgeId, "connecting In->In (wrong directions) should fail");
        expect (model.connect (1, 99, 2, 1) == invalidEdgeId, "connecting from a non-existent port should fail");

        const auto valid = model.connect (1, 2, 2, 1);
        expect (valid != invalidEdgeId, "a valid Out->In connection should succeed");
        expect (model.containsEdge (valid), "the valid edge should be stored");
    }

    void runCycleRejectedWithoutFeedbackDelayTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeGainNode (2));
        model.addNode (makeGainNode (3));

        const auto e1 = model.connect (1, 2, 2, 1); // 1 -> 2.
        const auto e2 = model.connect (2, 2, 3, 1); // 2 -> 3.
        expect (e1 != invalidEdgeId && e2 != invalidEdgeId, "the two non-cyclic edges should connect normally");

        const auto closing = model.connect (3, 2, 1, 1); // 3 -> 1, closes the loop.
        expect (closing == invalidEdgeId,
               "closing a cycle with three plain Gain nodes and no FeedbackDelay must be rejected");

        expect (model.containsEdge (e1) && model.containsEdge (e2),
               "a rejected proposal must not disturb the edges that already existed");
        expectEquals (model.getAllEdges().size(), (size_t) 2, "the rejected edge must not have been added at all");
    }

    void runCycleAcceptedWithFeedbackDelayTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeGainNode (2));
        model.addNode (makeFeedbackDelayNode (3));

        const auto e1 = model.connect (1, 2, 2, 1); // 1 -> 2.
        const auto e2 = model.connect (2, 2, 3, 1); // 2 -> FeedbackDelay.in.
        expect (e1 != invalidEdgeId && e2 != invalidEdgeId, "the two non-cyclic edges should connect normally");

        const auto closing = model.connect (3, 2, 1, 1); // FeedbackDelay.out -> 1.
        expect (closing != invalidEdgeId,
               "closing the same shape of cycle through a FeedbackDelay node must be accepted");
        expect (model.containsEdge (closing), "the accepted closing edge should be stored");
        expectEquals (model.getAllEdges().size(), (size_t) 3, "all three edges of the loop should now exist");
    }

    // 2 -> 1 closes a loop bypassing the FeedbackDelay.
    void runCycleBypassingFeedbackDelayRejectedTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeGainNode (2));
        model.addNode (makeFeedbackDelayNode (3));

        const auto e1 = model.connect (1, 2, 2, 1);
        const auto e2 = model.connect (2, 2, 3, 1);
        const auto e3 = model.connect (3, 2, 1, 1);
        expect (e1 != invalidEdgeId && e2 != invalidEdgeId && e3 != invalidEdgeId, "the FeedbackDelay loop is legal");

        expect (model.connect (2, 2, 1, 1) == invalidEdgeId, "2 -> 1 closes a loop no FeedbackDelay cuts");
        expectEquals (model.getAllEdges().size(), (size_t) 3, "the rejected edge must not have been added");

        // The batch load path applies the same rule.
        GraphModel restored;
        restored.addNode (makeGainNode (1));
        restored.addNode (makeGainNode (2));
        restored.addNode (makeFeedbackDelayNode (3));
        expect (restored.restoreEdge (1, 1, 2, 2, 1, 0.0f, false, true));
        expect (restored.restoreEdge (2, 2, 2, 3, 1, 0.0f, false, true));
        expect (restored.restoreEdge (3, 3, 2, 1, 1, 0.0f, false, true));
        expect (restored.restoreEdge (4, 2, 2, 1, 1, 0.0f, false, true));
        restored.rejectIllegalCyclesAfterBatchRestore();

        expect (! restored.containsEdge (4), "the bypassing edge must be rejected on load");
        expect (restored.containsEdge (1), "only the closing edge goes: 1 -> 2 stays");
        expect (restored.containsEdge (2) && restored.containsEdge (3), "the FeedbackDelay's own cables stay");

        // Nested loops: last-restored cables go first.
        // 1 -> 2 -> 3 survives.
        GraphModel nested;
        nested.addNode (makeGainNode (1));
        nested.addNode (makeGainNode (2));
        nested.addNode (makeGainNode (3));
        expect (nested.restoreEdge (10, 1, 2, 2, 1, 0.0f, false, true));
        expect (nested.restoreEdge (11, 2, 2, 3, 1, 0.0f, false, true));
        expect (nested.restoreEdge (12, 3, 2, 1, 1, 0.0f, false, true));
        expect (nested.restoreEdge (13, 3, 2, 2, 1, 0.0f, false, true));
        nested.rejectIllegalCyclesAfterBatchRestore();

        expect (nested.containsEdge (10) && nested.containsEdge (11), "the chain that closes no loop stays");
        expect (! nested.containsEdge (12) && ! nested.containsEdge (13), "each loop loses its closing cable");
        expectEquals (nested.getAllEdges().size(), (size_t) 2, "nothing else is removed");
    }

    // Follower modulating its own source is no cycle.
    // Control edges never become graph connections.
    void runControlEdgeIsNoCycleTest()
    {
        const auto makeFollower = [] (NodeId id)
        {
            NodeDescriptor d;
            d.id = id;
            d.kind = NodeKind::EnvelopeFollower;
            d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
            d.ports.push_back ({ 2, "Mod Out", PortKind::Control, PortDirection::Out, 0, false, 0.0f, 1.0f });
            return d;
        };

        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeFollower (2));

        const auto target = model.setControlTarget (1, 1, true);
        expect (target.has_value(), "the Gain param should take a Control input");
        if (! target.has_value())
            return;

        const auto mod = model.connect (2, 2, 1, target->id);
        expect (mod != invalidEdgeId, "Follower -> Gain level should connect");

        const auto audio = model.connect (1, 2, 2, 1);
        expect (audio != invalidEdgeId, "Gain -> Follower must connect: the Control edge back is no cycle");

        model.rejectIllegalCyclesAfterBatchRestore();
        expect (model.containsEdge (mod) && model.containsEdge (audio), "the load pass must keep both cables");
    }

    // Resampler has two live nodes; checked by count.
    void runResamplerLiveNodeLifecycleTest()
    {
        GraphModel model;
        const auto baselineNodeCount = model.getAudioProcessorGraph().getNumNodes();

        model.addNode (makeResamplerNode (1));
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount + 2,
                      "one logical Resampler node should add exactly two live graph nodes (capture + playback)");

        expect (model.getLiveProcessor (1) != nullptr, "the capture half should be reachable via getLiveProcessor");
        expect (model.getResamplerPlaybackProcessor (1) != nullptr,
               "the playback half should be reachable via getResamplerPlaybackProcessor");
        expect (model.getLiveProcessor (1) != model.getResamplerPlaybackProcessor (1),
               "capture and playback must be two genuinely distinct live processors");

        model.removeNode (1);
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount,
                      "removeNode must drop both halves, leaking neither");
    }

    void runSaveLoadRoundTripTest()
    {
        GraphModel model;
        model.addNode (makeInputNode (1));
        model.addNode (makeGainNode (2, 200.0f, 100.0f));
        model.addNode (makeOutputNode (3));
        const auto e1 = model.connect (1, 1, 2, 1);
        const auto e2 = model.connect (2, 2, 3, 1);
        model.setParam (2, 1, 0.42f);

        ProjectState state;
        state.saveFrom (model);

        GraphModel loaded;
        state.loadInto (loaded);

        expect (loaded.containsNode (1) && loaded.containsNode (2) && loaded.containsNode (3),
               "all nodes should survive the round-trip");

        const auto* gain = loaded.getNodeDescriptor (2);
        expect (gain != nullptr, "gain descriptor should survive the round-trip");
        expect (gain->kind == NodeKind::Gain, "kind should survive the round-trip");
        expectEquals (gain->canvasPosition.x, 200.0f, "canvas x should survive the round-trip");
        expectEquals (gain->canvasPosition.y, 100.0f, "canvas y should survive the round-trip");
        expectEquals (gain->params[0].defaultValue, 0.42f, "param value should survive the round-trip");

        expectEquals (loaded.getAllEdges().size(), (size_t) 2, "both edges should survive the round-trip");
        expect (loaded.containsEdge (e1) && loaded.containsEdge (e2),
               "edge ids must be preserved exactly, not regenerated - "
               "the frontend keys React Flow edges by id");
    }

    void runUndoRedoTest()
    {
        ProjectState state;

        // --- add: undo/redo ---
        state.addNode (makeGainNode (1, 100, 100));
        expect (state.getTree().getNumChildren() == 1, "one child after addNode");
        expect (state.canUndo(), "undo should be available after a mutation");

        state.undo();
        expect (state.getTree().getNumChildren() == 0, "tree should be empty after undoing the add");
        expect (! state.canUndo() && state.canRedo(), "undo exhausted, redo available");

        state.redo();
        expect (state.getTree().getNumChildren() == 1, "node should be back after redo");

        {
            GraphModel model;
            state.loadInto (model);
            const auto* desc = model.getNodeDescriptor (1);
            expect (desc != nullptr, "node should be restored after redo");
            expectEquals (desc->canvasPosition.x, 100.0f, "restored node's data should be intact, not just its presence");
        }

        // --- connect: undo/redo must preserve the exact edge id ---
        GraphModel model;
        state.loadInto (model);
        model.addNode (makeGainNode (2, 200, 200));
        state.addNode (makeGainNode (2, 200, 200));

        const auto edgeId = connectBoth (model, state, 1, 2, 2, 1);
        expect (edgeId != invalidEdgeId, "connect should succeed");
        expect (state.canUndo(), "connect should be undoable");

        state.undo();
        {
            GraphModel afterUndo;
            state.loadInto (afterUndo);
            expectEquals (afterUndo.getAllEdges().size(), (size_t) 0, "edge should be gone after undoing connect");
        }

        state.redo();
        {
            GraphModel afterRedo;
            state.loadInto (afterRedo);
            expectEquals (afterRedo.getAllEdges().size(), (size_t) 1, "edge should be back after redo");
            expect (afterRedo.containsEdge (edgeId),
                   "the redone edge must carry the exact same id as before undo - "
                   "this is the guarantee GraphModel::restoreEdge() exists for");
        }
    }

    // Disconnecting the active input must release its note.
    // Disconnecting an inactive input must not.
    void runMidiSwitchDisconnectActiveInputForceReleasesTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        NodeDescriptor sourceA;
        sourceA.id = 1;
        sourceA.kind = NodeKind::PianoRoll;
        sourceA.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceA);
        // Long note, like a key held while unplugging.
        model.setPianoRollPattern (1, { { 60, 0.0, 8.0, 1.0f } }, 8.0);

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PianoRoll;
        sourceB.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceB);
        // Never active; disconnecting it must do nothing.

        NodeDescriptor midiSwitch;
        midiSwitch.id = 3;
        midiSwitch.kind = NodeKind::MidiSwitch;
        midiSwitch.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (midiSwitch);
        model.setMidiSwitchState (3, MidiSwitchMode::Manual, 1, 4, {}, {});   // Manual: input 1 stays active.

        NodeDescriptor receiverDesc;
        receiverDesc.id = 4;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);   // source A -> MidiSwitch In 1, active.
        const auto edgeB = model.connect (2, 1, 3, 2);   // source B -> MidiSwitch In 2, inactive.
        const auto edgeOut = model.connect (3, 3, 4, 1); // MidiSwitch Out -> receiver.
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: input 1's note-on arrives and sustains.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "input 1's note-on should reach the receiver");

        // Disconnecting inactive input 2 must release nothing.
        model.disconnect (edgeB);
        receiver->receivedNoteOffPitches.clear();
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (receiver->receivedNoteOffPitches.empty(),
               "disconnecting an inactive input's edge must not force-release the active input's sounding note");

        // Active input's source is gone; release must happen.
        model.disconnect (edgeA);
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedNoteOffPitches.begin(), receiver->receivedNoteOffPitches.end(), 60)
                != receiver->receivedNoteOffPitches.end(),
               "disconnecting the active input's edge must force-release its still-sounding note - "
               "otherwise it stays stuck forever, and removing the link (what a user would naturally "
               "try) does nothing to stop it");

        // And it must not keep re-firing on every subsequent block.
        receiver->receivedNoteOffPitches.clear();
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (receiver->receivedNoteOffPitches.empty(), "the forced release must fire exactly once, not every block");

        graph.releaseResources();
    }

    // Edge taps are separate nodes needing explicit teardown.
    // Level math is tested in NodeProcessorTests.cpp.
    void runEdgeLevelTapLifecycleTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1, 0, 0));
        model.addNode (makeGainNode (2, 200, 0));

        expectWithinAbsoluteError (model.getEdgeLevel (999), 0.0f, 1.0e-6f,
                                   "an unknown edge id should read as silent, not error");
        expectWithinAbsoluteError (model.getEdgeRmsLevel (999), 0.0f, 1.0e-6f,
                                   "an unknown edge id's RMS should read as silent too, same as its peak");

        const auto baselineNodeCount = model.getAudioProcessorGraph().getNumNodes();

        const auto edgeId = model.connect (1, 2, 2, 1); // node 1 out -> node 2 in.
        expect (edgeId != invalidEdgeId, "connect should succeed");
        expectWithinAbsoluteError (model.getEdgeLevel (edgeId), 0.0f, 1.0e-6f,
                                   "a freshly-wired edge with no audio flowing yet should read 0");
        expectWithinAbsoluteError (model.getEdgeRmsLevel (edgeId), 0.0f, 1.0e-6f,
                                   "a freshly-wired edge's RMS should also read 0 before any audio flows");
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount + 1,
                      "connecting an edge should insert exactly one level-tap node into the live graph");

        model.disconnect (edgeId);
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount,
                      "disconnecting must remove the tap node along with the edge, not leak it");
        expectWithinAbsoluteError (model.getEdgeLevel (edgeId), 0.0f, 1.0e-6f,
                                   "a disconnected edge's level should read 0 again, not a stale value");
        expectWithinAbsoluteError (model.getEdgeRmsLevel (edgeId), 0.0f, 1.0e-6f,
                                   "a disconnected edge's RMS should read 0 again too");

        const auto edgeId2 = model.connect (1, 2, 2, 1);
        expect (edgeId2 != invalidEdgeId, "reconnecting should succeed");
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount + 1,
                      "reconnecting should insert exactly one tap again, not accumulate leftovers");

        model.removeNode (1);
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), baselineNodeCount - 1,
                      "removing a node must also remove any tap on an edge that touched it - "
                      "removeNode()'s own graph.removeNode() only cascades connection cleanup for the "
                      "node itself, not a separate tap node keyed by the edge's own id");
        expect (! model.containsEdge (edgeId2), "the edge touching the removed node should also be gone");
    }

    void runSetControlTargetTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeLfoNode (2));

        expect (! model.setControlTarget (999, 1, true).has_value(), "an unknown node should be rejected");
        expect (! model.setControlTarget (1, 999, true).has_value(), "an unknown param should be rejected");

        const auto port = model.setControlTarget (1, 1, true);
        expect (port.has_value(), "a valid, non-stepped param should accept becoming a modulation target");
        expect (port->kind == PortKind::Control && port->direction == PortDirection::In,
                "the created port should be a Control input port");

        expect (! model.setControlTarget (1, 1, true).has_value(),
                "re-enabling an already-mapped param should be rejected, not silently succeed twice");

        const auto edgeId = model.connect (2, 1, 1, port->id);
        expect (edgeId != invalidEdgeId, "a Control -> Control edge into the new port should connect");

        const auto removed = model.setControlTarget (1, 1, false);
        expect (removed.has_value() && removed->id == port->id, "disabling should return the port that was removed");
        expect (! model.containsEdge (edgeId), "disabling a modulation target should drop any edge wired into its port");

        const auto* gainDesc = model.getNodeDescriptor (1);
        expect (! gainDesc->params[0].mappedControlPort.has_value(),
                "disabling should clear the param's mappedControlPort");
        expectEquals (gainDesc->ports.size(), (size_t) 2,
                      "disabling should remove the Control port, leaving just the original 2");

        expect (! model.setControlTarget (1, 1, false).has_value(),
                "disabling an already-unmapped param should be rejected, not silently succeed");

        // Stepped params must never become modulation targets.
        auto stepped = makeGainNode (3);
        stepped.params[0].stepped = true;
        model.addNode (stepped);
        expect (! model.setControlTarget (3, 1, true).has_value(),
                "a stepped/discrete param must be rejected as a modulation target");

        auto quantized = makeGainNode (4);
        quantized.params[0].stepped = true;
        quantized.params[0].quantized = true;
        model.addNode (quantized);
        expect (model.setControlTarget (4, 1, true).has_value(), "a quantized stepped param accepts a cable");
    }

    /**
        The router delivers into a live processor every block.
        A 6 Hz LFO on Gain must sweep probe peaks.
    */
    void runModulationRoutingTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        // Real dB range, so the sweep is audible.
        model.addNode (makeGainNodeWithParam (1, { -60.0f, 12.0f }, false));
        model.addNode (makeLfoNode (2));

        const auto port = model.setControlTarget (1, 1, true);
        expect (port.has_value(), "setControlTarget(enable) should succeed on a non-stepped param");

        const auto* gainDescBefore = model.getNodeDescriptor (1);
        expect (gainDescBefore->params[0].mappedControlPort.has_value()
                && *gainDescBefore->params[0].mappedControlPort == port->id,
                "the param's mappedControlPort should point at the newly created port");

        const auto edgeId = model.connect (2, 1, 1, port->id);
        expect (edgeId != invalidEdgeId, "a Control -> Control edge should connect");

        model.setEdgeAmount (edgeId, 1.0f);   // full depth.
        model.setParam (1, 1, -12.0f);        // base gain = -12 dB.

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        auto* gainProcessor = model.getLiveProcessor (1);
        expect (gainProcessor != nullptr, "Gain node should have a live processor");

        juce::AudioBuffer<float> graphBuffer (2, 512);
        juce::MidiBuffer midi;

        float minPeak = 1.0e9f, maxPeak = -1.0e9f;

        // 40 blocks is ~465 ms, nearly 3 LFO cycles.
        for (int i = 0; i < 40; ++i)
        {
            graphBuffer.clear();
            graph.processBlock (graphBuffer, midi);      // advances the LFO's output cell.
            model.getModulationRouter().deliverBlock();   // pushes it into Gain's live param.

            juce::AudioBuffer<float> probe (2, 64);
            for (int ch = 0; ch < 2; ++ch)
                for (int s = 0; s < 64; ++s)
                    probe.setSample (ch, s, 1.0f);   // constant-amplitude probe signal.

            juce::MidiBuffer probeMidi;
            gainProcessor->processBlock (probe, probeMidi);

            const float peak = probe.getMagnitude (0, 0, 64);
            minPeak = juce::jmin (minPeak, peak);
            maxPeak = juce::jmax (maxPeak, peak);
        }

        expect (maxPeak - minPeak > 0.2f,
                "an LFO wired into Gain's param at full depth should sweep its live output over a visible "
                "range across a few dozen blocks");

        // The UI live-value cell must receive the value too.
        const auto liveValue = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveValue.has_value(), "a param with an active route should have a live value to report");
        if (liveValue.has_value())
            expect (*liveValue >= -60.0f && *liveValue <= 12.0f,
                    "the reported live value should be within Gain's own [-60, 12] dB range, same as the live processor's");

        expect (! model.getModulationRouter().tryGetLiveValue (2, 1).has_value(),
                "a param with no route ever built against it should report no live value, not a stale zero");
    }

    /**
        deliverBlock() must never race graph mutations.
        Passing means no crash, hang or sanitizer failure.
    */
    void runModulationConcurrencyStressTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        model.addNode (makeGainNode (1));
        model.addNode (makeLfoNode (2));

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        std::atomic<bool> stop { false };

        std::thread audioThread ([&model, &graph, &stop]
        {
            juce::AudioBuffer<float> buffer (2, 512);
            juce::MidiBuffer midi;

            while (! stop.load (std::memory_order_relaxed))
            {
                buffer.clear();
                graph.processBlock (buffer, midi);
                model.getModulationRouter().deliverBlock();
            }
        });

        const auto deadline = juce::Time::getMillisecondCounter() + 400;
        int iterations = 0;

        while (juce::Time::getMillisecondCounter() < deadline)
        {
            const auto port = model.setControlTarget (1, 1, true);
            if (port.has_value())
            {
                const auto edgeId = model.connect (2, 1, 1, port->id);
                if (edgeId != invalidEdgeId)
                    model.setEdgeAmount (edgeId, (iterations % 2 == 0) ? 1.0f : -1.0f);
            }

            juce::ignoreUnused (model.setControlTarget (1, 1, false));
            ++iterations;
        }

        stop.store (true, std::memory_order_relaxed);
        audioThread.join();

        expect (iterations > 0, "the message-thread topology-churn loop should have run at least once");
        expect (model.containsNode (1) && model.containsNode (2),
                "both nodes should still exist and be queryable after concurrent topology churn");
    }

    // Real signal must cross Group boundaries:
    // source -> Group -> GroupInput -> Gain -> GroupOutput -> sink.
    void runGroupBoundaryAudioTest()
    {
        GraphModel model;

        NodeDescriptor sourceDesc;
        sourceDesc.id = 1;
        sourceDesc.kind = NodeKind::PluginInstance;
        sourceDesc.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addPluginNode (sourceDesc, std::make_unique<ConstantAudioSource> (0.6f));

        NodeDescriptor group;
        group.id = 2;
        group.kind = NodeKind::Group;
        // Boundary ports share id 1; direction disambiguates.
        group.ports.push_back ({ 1, "In",  PortKind::Audio, PortDirection::In,  2 });
        group.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addNode (group);

        NodeDescriptor groupInput;
        groupInput.id = 3;
        groupInput.kind = NodeKind::GroupInput;
        groupInput.parentGroupId = 2;
        groupInput.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::Out, 2 });
        model.addNode (groupInput);

        NodeDescriptor groupOutput;
        groupOutput.id = 4;
        groupOutput.kind = NodeKind::GroupOutput;
        groupOutput.parentGroupId = 2;
        groupOutput.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::In, 2 });
        model.addNode (groupOutput);

        model.addNode (makeGainNode (5, 0.0f, 0.0f));   // the group's one member.
        model.setParam (5, 1, 0.0f);   // 0 dB, unity.

        NodeDescriptor sinkDesc;
        sinkDesc.id = 6;
        sinkDesc.kind = NodeKind::PluginInstance;
        sinkDesc.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::In, 2 });
        auto sinkInstance = std::make_unique<AudioCaptureSink>();
        auto* sink = sinkInstance.get();
        model.addPluginNode (sinkDesc, std::move (sinkInstance));

        const auto e1 = model.connect (1, 1, 2, 1);   // source -> Group.In.
        const auto e2 = model.connect (3, 1, 5, 1);   // GroupInput -> member.in.
        const auto e3 = model.connect (5, 2, 4, 1);   // member.out -> GroupOutput.
        const auto e4 = model.connect (2, 1, 6, 1);   // Group.Out -> sink.

        expect (e1 != invalidEdgeId && e2 != invalidEdgeId && e3 != invalidEdgeId && e4 != invalidEdgeId,
               "every boundary-crossing and internal edge should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);

        expect (! sink->lastSamples.empty() && sink->lastSamples[0] > 0.001f,
               "audio from the external source should reach the sink through the group's boundary redirect - "
               "if this reads silent, wireLiveConnection's Group case failed to route real signal, not just "
               "metadata");
        expectWithinAbsoluteError (sink->lastSamples[0], 0.6f, 0.02f,
                                   "the captured value should be source(0.6) * member gain(0 dB), proving the "
                                   "signal genuinely passed through GroupInput -> Gain -> GroupOutput, not "
                                   "some other accidental path");

        graph.releaseResources();
    }

    // A cycle through a Group boundary must be rejected.
    // Boundary wires name the Group, so Tarjan sees it.
    void runGroupBoundaryCycleRejectedTest()
    {
        GraphModel model;

        NodeDescriptor group;
        group.id = 1;
        group.kind = NodeKind::Group;
        group.ports.push_back ({ 1, "In",  PortKind::Audio, PortDirection::In,  2 });
        group.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addNode (group);

        model.addNode (makeGainNode (2, 0, 0));   // an "external" node.

        const auto e1 = model.connect (2, 2, 1, 1);   // external.out -> Group.In.
        expect (e1 != invalidEdgeId, "the first leg should connect fine");

        const auto e2 = model.connect (1, 1, 2, 1);   // Group.Out -> external.in, closing a 2-cycle.
        expect (e2 == invalidEdgeId,
               "wiring the group's output back into the same external node's input should be rejected as a "
               "cycle, exactly like two ordinary nodes would be - the Group-boundary redirect must not create "
               "a live cycle Tarjan's metadata-level check can't see");
    }

    void runGroupInnerPathCycleTest()
    {
        const auto addGroup = [] (GraphModel& model, NodeId group)
        {
            NodeDescriptor g;
            g.id = group;
            g.kind = NodeKind::Group;
            g.ports.push_back ({ 1, "In",  PortKind::Audio, PortDirection::In,  2 });
            g.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
            model.addNode (g);

            NodeDescriptor in;
            in.id = group + 1;
            in.kind = NodeKind::GroupInput;
            in.parentGroupId = group;
            in.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::Out, 2 });
            model.addNode (in);

            NodeDescriptor out;
            out.id = group + 2;
            out.kind = NodeKind::GroupOutput;
            out.parentGroupId = group;
            out.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::In, 2 });
            model.addNode (out);
        };

        {
            // No inner path, so the outer loop is not live.
            GraphModel model;
            addGroup (model, 1);
            model.addNode (makeGainNode (10));
            model.addNode (makeGainNode (11));

            expect (model.connect (10, 2, 1, 1) != invalidEdgeId);
            expect (model.connect (1, 1, 10, 1) != invalidEdgeId, "no inner path: the outer loop is open");
            expect (model.connect (2, 1, 11, 1) != invalidEdgeId);
            expect (model.connect (11, 2, 3, 1) == invalidEdgeId, "the inner cable closing the loop is refused");
        }

        {
            // A Tunnel In inside, its Out outside.
            GraphModel model;
            addGroup (model, 1);

            auto tunnelIn = NodeDescriptor {};
            tunnelIn.id = 10;
            tunnelIn.kind = NodeKind::TunnelIn;
            tunnelIn.parentGroupId = 1;
            tunnelIn.tunnelChannel = "G";
            tunnelIn.ports.push_back (tunnelPortDescriptor (NodeKind::TunnelIn, PortKind::Audio));
            model.addNode (tunnelIn);

            auto tunnelOut = NodeDescriptor {};
            tunnelOut.id = 11;
            tunnelOut.kind = NodeKind::TunnelOut;
            tunnelOut.tunnelChannel = "G";
            tunnelOut.ports.push_back (tunnelPortDescriptor (NodeKind::TunnelOut, PortKind::Audio));
            model.addNode (tunnelOut);

            model.addNode (makeGainNode (12));

            expect (model.connect (2, 1, 10, 1) != invalidEdgeId);
            expect (model.connect (11, 1, 12, 1) != invalidEdgeId);
            expect (model.connect (12, 2, 1, 1) == invalidEdgeId,
                    "Gain -> Group -> Tunnel -> Gain is a live loop and must be refused");
        }
    }

    void runGroupMidiPortsStaySeparateTest()
    {
        GraphModel model;
        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 64);
        graph.prepareToPlay (44100.0, 64);

        const PortDescriptor midiOut { 1, "Out", PortKind::Midi, PortDirection::Out, 0 };
        const PortDescriptor midiIn { 1, "In", PortKind::Midi, PortDirection::In, 0 };

        const auto addShell = [&] (NodeId id, PortDescriptor port, std::unique_ptr<juce::AudioPluginInstance> instance)
        {
            NodeDescriptor d;
            d.id = id;
            d.kind = NodeKind::PluginInstance;
            d.ports.push_back (port);
            model.addPluginNode (d, std::move (instance));
        };

        addShell (1, midiOut, std::make_unique<NoteSourcePlugin> (64));
        addShell (2, midiOut, std::make_unique<NoteSourcePlugin> (65));

        NodeDescriptor group;
        group.id = 3;
        group.kind = NodeKind::Group;
        group.ports.push_back ({ 1, "A In", PortKind::Midi, PortDirection::In, 0 });
        group.ports.push_back ({ 2, "B In", PortKind::Midi, PortDirection::In, 0 });
        group.ports.push_back ({ 3, "A Out", PortKind::Midi, PortDirection::Out, 0 });
        group.ports.push_back ({ 4, "B Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (group);

        NodeDescriptor groupInput;
        groupInput.id = 4;
        groupInput.kind = NodeKind::GroupInput;
        groupInput.parentGroupId = 3;
        groupInput.ports.push_back ({ 1, "A In", PortKind::Midi, PortDirection::Out, 0 });
        groupInput.ports.push_back ({ 2, "B In", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (groupInput);

        NodeDescriptor groupOutput;
        groupOutput.id = 5;
        groupOutput.kind = NodeKind::GroupOutput;
        groupOutput.parentGroupId = 3;
        groupOutput.ports.push_back ({ 3, "A Out", PortKind::Midi, PortDirection::In, 0 });
        groupOutput.ports.push_back ({ 4, "B Out", PortKind::Midi, PortDirection::In, 0 });
        model.addNode (groupOutput);

        auto sinkA = std::make_unique<MidiRecordingPlugin>();
        auto sinkB = std::make_unique<MidiRecordingPlugin>();
        auto* a = sinkA.get();
        auto* b = sinkB.get();
        addShell (6, midiIn, std::move (sinkA));
        addShell (7, midiIn, std::move (sinkB));

        expect (model.connect (1, 1, 3, 1) != invalidEdgeId);
        expect (model.connect (2, 1, 3, 2) != invalidEdgeId);
        expect (model.connect (4, 1, 5, 3) != invalidEdgeId);
        expect (model.connect (4, 2, 5, 4) != invalidEdgeId);
        expect (model.connect (3, 3, 6, 1) != invalidEdgeId);
        expect (model.connect (3, 4, 7, 1) != invalidEdgeId);

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);

        const auto has = [] (const std::vector<int>& v, int pitch) { return std::find (v.begin(), v.end(), pitch) != v.end(); };
        expect (has (a->receivedPitches, 64) && ! has (a->receivedPitches, 65), "A should hear only its own source");
        expect (has (b->receivedPitches, 65) && ! has (b->receivedPitches, 64), "B should hear only its own source");

        // Dropping port B on both I/O nodes keeps A live.
        model.setNodePorts (4, { groupInput.ports[0] }, {});
        model.setNodePorts (5, { groupOutput.ports[0] }, {});
        a->receivedPitches.clear();
        b->receivedPitches.clear();
        graph.processBlock (buffer, midi);
        expect (has (a->receivedPitches, 64), "A should survive B's removal");
        expect (b->receivedPitches.empty(), "B lost its path");

        model.removeNode (4);
        model.removeNode (5);
        a->receivedPitches.clear();
        graph.processBlock (buffer, midi);
        expect (a->receivedPitches.empty(), "removing the I/O nodes must drop their hidden ports");

        graph.releaseResources();
    }

    void runMidiMappingOnGroupMirrorTest()
    {
        GraphModel model;
        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 64);
        graph.prepareToPlay (44100.0, 64);

        NodeDescriptor group;
        group.id = 10;
        group.kind = NodeKind::Group;
        ParamDescriptor mirror { 1, "Gain", 0.0f, { 0.0f, 1.0f }, true };
        mirror.groupExposedFromNode = 11;
        mirror.groupExposedFromParam = 1;
        group.params.push_back (mirror);
        model.addNode (group);

        auto member = makeGainNode (11);
        member.parentGroupId = 10;
        member.params[0].defaultValue = 0.0f;
        member.params[0].exposedToGroup = true;
        model.addNode (member);

        GraphModel::MidiModulationRoute route;
        route.mappingId = 1;
        route.targetNodeId = 10;
        route.targetParamId = 1;
        route.amount = 1.0f;
        model.setMidiModulationRoutes ({ route });
        model.getModulationRouter().getOrCreateMidiHeldValueCell (1)->store (1.0f);

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // Full bipolar depth sweeps half the travel.
        const auto live = model.getModulationRouter().tryGetLiveValue (11, 1);
        expect (live.has_value(), "the member param should be a live MIDI target");
        if (live.has_value())
            expectWithinAbsoluteError (*live, 0.5f, 0.02f);
        expect (model.isMidiModulationTarget (11, 1), "setParam must keep the member's base cell in step");

        graph.releaseResources();
    }


    void runModulationFollowsPluginProcessorTest()
    {
        GraphModel model;
        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 64);
        graph.prepareToPlay (44100.0, 64);

        NodeDescriptor desc;
        desc.id = 1;
        desc.kind = NodeKind::PluginInstance;
        desc.params.push_back ({ 0, "Level", 0.0f, { 0.0f, 1.0f }, true });
        model.addNode (desc);

        GraphModel::MidiModulationRoute route;
        route.mappingId = 1;
        route.targetNodeId = 1;
        route.targetParamId = 0;
        route.amount = 1.0f;
        model.setMidiModulationRoutes ({ route });
        model.getModulationRouter().getOrCreateMidiHeldValueCell (1)->store (1.0f);

        const auto renderedValue = [&] (const juce::AudioProcessor& plugin)
        {
            juce::AudioBuffer<float> buffer (2, 64);
            juce::MidiBuffer midi;
            graph.processBlock (buffer, midi);
            model.getModulationRouter().deliverBlock();
            return plugin.getParameters().getUnchecked (0)->getValue();
        };

        auto late = std::make_unique<SingleParamPlugin>();
        const auto* lateRaw = late.get();
        model.addPluginNode (desc, std::move (late));
        expectWithinAbsoluteError (renderedValue (*lateRaw), 0.5f, 0.02f, "a late processor must be driven");

        auto fresh = std::make_unique<SingleParamPlugin>();
        const auto* freshRaw = fresh.get();
        model.replaceLiveProcessor (1, std::move (fresh));
        expectWithinAbsoluteError (renderedValue (*freshRaw), 0.5f, 0.02f, "a replacement must be driven");

        graph.releaseResources();
    }

    void runIllegalCycleRejectedOnBatchRestoreTest()
    {
        // Corrupt files can hold cycles connect() refuses.
        // loadInto() rejects them in one batch pass.
        ProjectState state;
        state.addNode (makeGainNode (1));
        state.addNode (makeGainNode (2));
        state.addNode (makeGainNode (3));

        // 1 -> 2 -> 3 -> 1, no FeedbackDelay: illegal.
        state.connect (101, 1, 2, 2, 1);
        state.connect (102, 2, 2, 3, 1);
        state.connect (103, 3, 2, 1, 1);

        GraphModel model;
        state.loadInto (model);

        expectEquals ((int) model.getAllNodes().size(), 3,
                      "all three nodes should still load - only the illegal edges are rejected");
        expect (model.containsEdge (101) && model.containsEdge (102),
                "1->2 and 2->3 close no loop on their own and must stay");
        expect (! model.containsEdge (103), "edge 3->1, restored last, closes the cycle and must be rejected");
    }
};

static GraphModelTests graphModelTests;

} // namespace loom
