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

    // Port ids match buildDescriptor's Meter case.
    NodeDescriptor makeMeterNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Meter;
        d.canvasPosition = { 400.0f, 200.0f };
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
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

    // Ids match buildDescriptor's Oscillator case.
    NodeDescriptor makeOscillatorNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Oscillator;
        d.canvasPosition = { 100.0f, 100.0f };
        d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        // FM In sums wider sources, as in production.
        d.ports.push_back ({ 3, "FM In", PortKind::Audio, PortDirection::In, 1, /* sumsWiderSources */ true });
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

    // Envelope subset used by the sub-block test.
    NodeDescriptor makeEnvelopeNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Envelope;
        d.canvasPosition = { 0.0f, 400.0f };
        d.ports.push_back ({ EnvelopeProcessor::modOutPortId, "Mod Out", PortKind::Control, PortDirection::Out, 0,
                              false, 0.0f, 1.0f });
        d.ports.push_back ({ 2, "Retrigger", PortKind::Midi, PortDirection::In, 0 });
        d.params.push_back ({ EnvelopeProcessor::syncEnabledParamId, "Sync", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
        d.params.push_back ({ EnvelopeProcessor::attackMsParamId, "Attack", 10.0f, { 0.0f, 5000.0f }, true });
        d.params.push_back ({ EnvelopeProcessor::decayMsParamId, "Decay", 150.0f, { 1.0f, 5000.0f }, true });
        d.params.push_back ({ EnvelopeProcessor::sustainLevelParamId, "Sustain", 0.7f, { 0.0f, 1.0f }, true });
        d.params.push_back ({ EnvelopeProcessor::releaseMsParamId, "Release", 300.0f, { 1.0f, 5000.0f }, true });
        return d;
    }

    // Oscillator with Coarse Tune, for a Control target.
    NodeDescriptor makeOscillatorNodeWithCoarseTune (NodeId id)
    {
        NodeDescriptor d = makeOscillatorNode (id);
        d.params.push_back ({ OscillatorProcessor::coarseTuneParamId, "Coarse Tune", 0.0f, { -24.0f, 24.0f }, true });
        return d;
    }

    // Records what deliverBlock() sends, with no processor.
    // Ramp buffers are copied: valid only during call.
    class RecordingParamTarget final : public ParameterizedNode
    {
    public:
        void setParamValue (uint32_t, float value) override { scalarCalls.push_back (value); }

        void setParamValueRamp (uint32_t, const float* values, int numSamples) override
        {
            rampCalls.emplace_back (values, values + numSamples);
        }

        std::vector<float> scalarCalls;
        std::vector<std::vector<float>> rampCalls;
    };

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

    // Mono capture sink, checking truncation without sumsWiderSources.
    // JUCE checks the live bus, so mono is real.
    class MonoAudioCaptureSink final : public juce::AudioPluginInstance
    {
    public:
        MonoAudioCaptureSink()
            : juce::AudioPluginInstance (BusesProperties().withInput ("In", juce::AudioChannelSet::mono()))
        {
        }

        const juce::String getName() const override { return "MonoAudioCaptureSink"; }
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
}

class GraphModelTests final : public juce::UnitTest
{
public:
    GraphModelTests() : juce::UnitTest ("GraphModel", "Loom") {}

    void runTest() override
    {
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

        beginTest ("a FeedbackDelay caps every render pass at its fixed loop length while it exists");
        {
            GraphModel model;
            auto& transport = model.getTransportState();
            expectEquals (transport.getMaxPassLength(), 0, "no FeedbackDelay, no cap");

            model.addNode (makeFeedbackDelayNode (1));
            model.addNode (makeFeedbackDelayNode (2));
            expectEquals (transport.getMaxPassLength(), FeedbackDelayState::loopDelaySamples);

            model.removeNode (1);
            expectEquals (transport.getMaxPassLength(), FeedbackDelayState::loopDelaySamples, "one is still there");

            model.removeNode (2);
            expectEquals (transport.getMaxPassLength(), 0, "the last one gone lifts the cap");

            model.addNode (makeFeedbackDelayNode (3));
            model.clear();
            expectEquals (transport.getMaxPassLength(), 0, "clear() lifts it too");
        }

        beginTest ("addLiveResamplerNode creates two live graph nodes; removeNode drops both");
        runResamplerLiveNodeLifecycleTest();

        beginTest ("getUpstreamAudioLatencySamples sums the longest upstream audio chain and terminates on a legal cycle");
        runUpstreamAudioLatencyTest();

        beginTest ("Oscillator FM In: a stereo source's L and R channels are both wired into the mono port and their signal is actually summed, not truncated to channel 0");
        runOscillatorFmInSumsStereoSourceTest();

        beginTest ("saveFrom / loadInto round-trip preserves nodes, params, and edge ids exactly");
        runSaveLoadRoundTripTest();

        beginTest ("undo/redo round-trips restore the prior GraphModel state exactly");
        runUndoRedoTest();

        beginTest ("a PianoRoll node's MIDI Out, wired to a plugin's MIDI In, actually delivers notes through the live graph");
        runPianoRollMidiWiringTest();

        beginTest ("a real MIDI edge into Sequencer's Trigger In port cuts and restarts the live pattern through the graph");
        runSequencerTriggerWiringTest();

        beginTest ("a MidiSwitch node with two distinct wired MIDI sources only ever passes through one at a time, switching at the grid boundary with a forced note-off");
        runMidiSwitchWiringTest();

        beginTest ("ScaleFit's Key input, wired through the live graph, changes the root without its own notes reaching MIDI Out; removing the node drops its hidden side inputs");
        runScaleFitKeyWiringTest();

        beginTest ("a MIDI Splitter's outputs, wired through the live graph, each deliver only their own key range; removing the node drops its hidden outputs");
        runMidiSplitterWiringTest();

        beginTest ("disconnecting the edge feeding a MidiSwitch's active input force-releases its still-sounding note; disconnecting an inactive input's edge does not");
        runMidiSwitchDisconnectActiveInputForceReleasesTest();

        beginTest ("a MidiSwitch node's dedicated Trigger In port, wired through the live graph, arms Trigger mode's own step list on each real Note On and commits on the next grid boundary");
        runMidiSwitchTriggerWiringTest();

        beginTest ("an AudioSwitch node with two distinct wired audio sources only ever passes through one at a time, crossfading at the grid boundary");
        runAudioSwitchWiringTest();

        beginTest ("an audio edge's level tap is queryable and is inserted/removed exactly once per connect/disconnect/removeNode");
        runEdgeLevelTapLifecycleTest();

        beginTest ("a Meter node passes audio through unchanged and reports its input edge's real peak/RMS");
        runMeterNodePassthroughTest();

        beginTest ("setControlTarget adds/removes a Control port, rejects stepped/unknown/duplicate targets");
        runSetControlTargetTest();

        beginTest ("a Control edge from an LFO actually sweeps the target's live parameter, via ModulationRouter");
        runModulationRoutingTest();

        beginTest ("sub-dividing a device callback delivers a 0ms-Attack Envelope's modulation within one sub-block "
                   "of the note, versus one full device buffer when not subdivided");
        runSubBlockModulationLatencyTest();

        beginTest ("ModulationRouter::deliverBlock survives concurrent topology churn on another thread");
        runModulationConcurrencyStressTest();

        beginTest ("Macro: two knobs on one node drive two targets independently through the live graph, "
                   "and removing a knob drops both its own and every renumbered knob's edges");
        runMacroModulationTest();

        beginTest ("ModulationRouter modulates a logarithmic param (e.g. a frequency knob) by a consistent "
                   "percentage of its knob sweep, not a fixed linear amount that 'speeds up' near one end");
        runLogarithmicModulationTest();

        beginTest ("ModulationRouter::deliverBlock resolves a genuine per-sample curve when a route's source "
                   "varies within the block, and falls back to a single value when it doesn't");
        runPerSampleModulationRampTest();

        beginTest ("ModulationRouter::deliverBlock delivers a one-block-ahead linear extrapolation of a moving "
                   "source, and the raw value (no extrapolation) on the first block and for a flat source");
        runModulationExtrapolationTest();

        beginTest ("M-MIDI.5: setMidiModulationRoutes builds a real ModulationRouter route for a continuous "
                   "target, delivered additively on top of base with genuine amount/unipolar math");
        runMidiModulationRoutingTest();

        beginTest ("M-MIDI.5: setParam refreshes a MIDI-mapped target's base cell even with no mappedControlPort "
                   "(a MIDI mapping bypasses the port/edge layer entirely)");
        runMidiModulationBaseCellRefreshTest();

        beginTest ("real audio crosses a Group's boundary redirect end-to-end (source -> Group.In -> GroupInput -> member -> GroupOutput -> Group.Out -> sink)");
        runGroupBoundaryAudioTest();

        beginTest ("a live cycle through a Group's boundary redirect is still rejected by the ordinary metadata-level Tarjan check");
        runGroupBoundaryCycleRejectedTest();

        beginTest ("setGroupParamExposed mirrors a member param onto its parent Group, setParam redirects/forward-syncs both ways, and nested re-exposure chains correctly");
        runSetGroupParamExposedTest();

        beginTest ("a Control edge landing on a Group's exposed-param mirror actually modulates the real source's live value, and un-exposing cleans up the mirror's own port/edge");
        runGroupExposedParamModulationTest();

        beginTest ("a Control-kind boundary port on GroupInput/GroupOutput routes modulation across the group boundary both directions, and a disconnected inner leg drops the route safely");
        runGroupBoundaryModulationTest();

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

    void runUpstreamAudioLatencyTest()
    {
        GraphModel model;
        model.addNode (makeGainNode (1));
        model.addNode (makeGainNode (2));
        model.addNode (makeResamplerNode (3));

        // Set latency by hand instead of hosting plugins.
        if (auto* p = model.getLiveProcessor (1)) p->setLatencySamples (128);
        if (auto* p = model.getLiveProcessor (2)) p->setLatencySamples (64);

        expectEquals (model.getUpstreamAudioLatencySamples (3), 0, "nothing is wired into Audio In yet");

        expect (model.connect (1, 2, 2, 1) != invalidEdgeId, "Gain1.out -> Gain2.in");
        expect (model.connect (2, 2, 3, 1) != invalidEdgeId, "Gain2.out -> Resampler.Audio In");

        expectEquals (model.getUpstreamAudioLatencySamples (2), 128, "one hop upstream reports that hop's own latency");
        expectEquals (model.getUpstreamAudioLatencySamples (3), 192, "two hops sum along the path");

        // Legal Resampler loop: the walk must terminate.
        expect (model.connect (3, 2, 1, 1) != invalidEdgeId, "Resampler.Audio Out -> Gain1.in closes a legal cycle");
        expectEquals (model.getUpstreamAudioLatencySamples (3), 192,
                      "a cycle through the Resampler must not change (or unbound) the figure");
    }

    // FM In must sum stereo into its mono input.
    // Other mono ports still truncate, tested below.
    // The edge tap's peak shows what arrives.
    void runOscillatorFmInSumsStereoSourceTest()
    {
        GraphModel model;

        NodeDescriptor sourceDesc;
        sourceDesc.id = 1;
        sourceDesc.kind = NodeKind::PluginInstance;
        sourceDesc.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        // Equal channels: summing reads 2x, truncation 1x.
        constexpr float channelValue = 0.3f;
        model.addPluginNode (sourceDesc, std::make_unique<ConstantAudioSource> (channelValue));

        const auto oscId = model.addNode (makeOscillatorNode (2));
        const auto* desc = model.getNodeDescriptor (oscId);
        expect (desc != nullptr);
        PortId fmInPort = 0;
        for (const auto& p : desc->ports)
            if (p.kind == PortKind::Audio && p.direction == PortDirection::In)
                fmInPort = p.id;
        expect (fmInPort != 0, "Oscillator should have its FM In port");

        const auto edgeId = model.connect (1, 1, oscId, fmInPort);
        expect (edgeId != invalidEdgeId, "a stereo source's Audio Out should connect into FM In's mono port");

        auto& graph = model.getAudioProcessorGraph();

        // Both source channels wire to the tap's mono channel.
        // The source's graph node id equals its NodeId.
        const juce::AudioProcessorGraph::NodeID sourceGraphId { 1 };
        std::vector<juce::AudioProcessorGraph::Connection> fromSource;
        for (const auto& c : graph.getConnections())
            if (c.source.nodeID == sourceGraphId)
                fromSource.push_back (c);

        expectEquals (fromSource.size(), (size_t) 2,
                      "both of the source's channels should be wired into FM In's tap, not just channel 0");

        bool sawChannel0 = false;
        bool sawChannel1 = false;
        juce::AudioProcessorGraph::NodeID tapNodeId {};
        for (const auto& c : fromSource)
        {
            expectEquals (c.destination.channelIndex, 0,
                          "every one of the source's channels must land on the tap's single (mono) channel");
            if (tapNodeId == juce::AudioProcessorGraph::NodeID {})
                tapNodeId = c.destination.nodeID;
            else
                expectEquals ((int) c.destination.nodeID.uid, (int) tapNodeId.uid,
                              "both channels must land on the SAME tap node, not two different ones");

            if (c.source.channelIndex == 0)
                sawChannel0 = true;
            else if (c.source.channelIndex == 1)
                sawChannel1 = true;
        }
        expect (sawChannel0, "source channel 0 (Left) should be wired into the tap");
        expect (sawChannel1, "source channel 1 (Right) should ALSO be wired into the tap, not dropped");

        // Signal check: the tap peak shows both summed.
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        // Several blocks let the tap ballistics settle.
        for (int i = 0; i < 40; ++i)
            graph.processBlock (buffer, midi);

        expectWithinAbsoluteError (model.getEdgeLevel (edgeId), channelValue * 2.0f, 0.02f,
                                   "FM In's tap should report BOTH channels summed (2x a constant equal-"
                                   "valued stereo source) - reading back 1x would mean only channel 0 "
                                   "survived, the exact truncation bug this fix addresses");
        expectWithinAbsoluteError (model.getEdgeRmsLevel (edgeId), channelValue * 2.0f, 0.02f,
                                   "and its RMS too - a constant-DC source has peak == RMS by construction");

        graph.releaseResources();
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

    void runPianoRollMidiWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        NodeDescriptor pianoRoll;
        pianoRoll.id = 1;
        pianoRoll.kind = NodeKind::PianoRoll;
        pianoRoll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (pianoRoll);
        model.setPianoRollPattern (1, { { 60, 0.0, 0.25, 1.0f } }, 4.0);

        NodeDescriptor receiverDesc;
        receiverDesc.id = 2;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeId = model.connect (1, 1, 2, 1);
        expect (edgeId != invalidEdgeId, "a Midi Out -> Midi In edge should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);

        expect (! receiver->receivedPitches.empty() && receiver->receivedPitches[0] == 60,
               "the plugin node wired to the piano roll's MIDI Out should actually receive its note-on - "
               "proves GraphModel::wireLiveConnection's Midi branch delivers real events through a live "
               "AudioProcessorGraph, not just that connect() records the topology");

        graph.releaseResources();
    }

    void runSequencerTriggerWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);   // samplesPerBeat=800, block=200=0.25 beat.

        NodeDescriptor sequencer;
        sequencer.id = 1;
        sequencer.kind = NodeKind::Sequencer;
        sequencer.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        sequencer.ports.push_back ({ 2, "Trigger", PortKind::Midi, PortDirection::In, 0 });
        model.addNode (sequencer);
        model.setSequencerPattern (1, { { 60, 0.0, 2.0, 1.0f } }, 4.0);

        NodeDescriptor triggerSource;
        triggerSource.id = 2;
        triggerSource.kind = NodeKind::PianoRoll;
        triggerSource.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (triggerSource);
        // Trigger pulse while step 0 still sounds.
        // Pitch 1 shows trigger pitch is irrelevant.
        model.setPianoRollPattern (2, { { 1, 0.5625, 0.05, 1.0f } }, 8.0);

        NodeDescriptor receiverDesc;
        receiverDesc.id = 3;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeTrigger = model.connect (2, 1, 1, 2);   // trigger source -> Sequencer's Trigger In.
        const auto edgeOut = model.connect (1, 1, 3, 1);       // Sequencer MIDI Out -> receiver.
        expect (edgeTrigger != invalidEdgeId && edgeOut != invalidEdgeId);

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);
        model.getTransportState().play();

        juce::AudioBuffer<float> buffer (0, 200);
        juce::MidiBuffer midi;

        for (int block = 0; block < 3; ++block)
        {
            midi.clear();
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        // The block 2 pulse must retrigger the Sequencer.
        // That proves the MIDI edge actually delivers.
        expect (receiver->receivedPitches.size() >= 2,
                "the receiver should see the initial note-on and at least one trigger-restarted note-on");
        expect (! receiver->receivedNoteOffPitches.empty(),
                "the trigger's own cut must forward a real note-off too");
        for (auto p : receiver->receivedPitches)
            expectEquals (p, SequencerProcessor::fixedPitch,
                          "every emitted note must still be fixedPitch, regardless of the trigger source's own pitch (1)");

        graph.releaseResources();
    }

    // End to end: only one source passes at a time.
    // A switch forces a note-off for the outgoing note.
    // samplesPerBeat 800, 1/4-bar grid, block 200 samples.
    void runMidiSwitchWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        NodeDescriptor sourceA;
        sourceA.id = 1;
        sourceA.kind = NodeKind::PianoRoll;
        sourceA.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceA);
        // Still sounding at the switch: forced note-off path.
        model.setPianoRollPattern (1, { { 60, 0.0, 4.0, 1.0f } }, 8.0);

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PianoRoll;
        sourceB.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceB);
        // Pitch 72 at the boundary proves input B flows.
        // Pitch 70 while A is active must never pass.
        model.setPianoRollPattern (2, { { 70, 0.25, 0.2, 1.0f }, { 72, 0.5, 4.0, 1.0f } }, 8.0);

        NodeDescriptor midiSwitch;
        midiSwitch.id = 3;
        midiSwitch.kind = NodeKind::MidiSwitch;
        midiSwitch.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (midiSwitch);
        // 1/4 bar grid, Manual mode.
        model.setMidiSwitchState (3, MidiSwitchMode::Manual, 1, 4, {}, {});

        NodeDescriptor receiverDesc;
        receiverDesc.id = 4;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);   // source A -> MidiSwitch In 1.
        const auto edgeB = model.connect (2, 1, 3, 2);   // source B -> MidiSwitch In 2.
        const auto edgeOut = model.connect (3, 3, 4, 1); // MidiSwitch Out -> receiver.
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges (two distinct MIDI sources into two different MidiSwitch inputs, "
               "plus its own MIDI Out into a receiver) should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: A's note-on arrives; B starts in block 1.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);

        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "before any switch, input 1 (source A, pitch 60) should be the one passed through");
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 72)
                == receiver->receivedPitches.end(),
               "source B's pitch 72 must not appear before the switch - only one input is ever active at a time");

        // The queued switch lands at beat 0.5.
        model.queueMidiSwitchInput (3, 2);

        receiver->receivedPitches.clear();

        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);

        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 70)
                == receiver->receivedPitches.end(),
               "source B's note from before the switch sample must not pass");
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 72)
                != receiver->receivedPitches.end(),
               "after the switch lands, input 2 (source B, pitch 72) should now be passed through");
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                == receiver->receivedPitches.end(),
               "source A's pitch 60 must not appear again after the switch away from it - only one input "
               "is ever active at a time, and switching does not replay the outgoing input's note-on");

        expect (std::find (receiver->receivedNoteOffPitches.begin(), receiver->receivedNoteOffPitches.end(), 60)
                != receiver->receivedNoteOffPitches.end(),
               "switching away from input 1 must force a note-off for its still-sounding pitch 60 - "
               "the whole point of forced note-offs on switch is that the outgoing source never gets to "
               "end its own note naturally");

        graph.releaseResources();
    }

    // Key D puts C# in D major, so it passes.
    // The Key note never reaches MIDI Out.
    void runScaleFitKeyWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        const auto addRoll = [&] (NodeId id, int pitch)
        {
            NodeDescriptor roll;
            roll.id = id;
            roll.kind = NodeKind::PianoRoll;
            roll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
            model.addNode (roll);
            // From block 1: block 0 carries each edge's CC 123.
            model.setPianoRollPattern (id, { { pitch, 0.25, 4.0, 1.0f } }, 8.0);
        };
        addRoll (1, 61);   // melody.
        addRoll (2, 62);   // key.

        const auto nodesBefore = model.getAudioProcessorGraph().getNumNodes();

        NodeDescriptor fit;
        fit.id = 3;
        fit.kind = NodeKind::ScaleFit;
        nodeKindTraits (NodeKind::ScaleFit).buildDescriptor (fit);
        model.addNode (fit);

        NodeDescriptor receiverDesc;
        receiverDesc.id = 4;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeMelody = model.connect (1, 1, 3, ScaleFitProcessor::midiInPortId);
        const auto edgeKey = model.connect (2, 1, 3, ScaleFitProcessor::keyInPortId);
        const auto edgeOut = model.connect (3, ScaleFitProcessor::midiOutPortId, 4, 1);
        expect (edgeMelody != invalidEdgeId && edgeKey != invalidEdgeId && edgeOut != invalidEdgeId,
                "melody, Key and MIDI Out edges should all connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);
        for (int block = 0; block < 2; ++block)
        {
            juce::MidiBuffer midi;
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        const auto received = [&] (int pitch)
        {
            return std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), pitch)
                   != receiver->receivedPitches.end();
        };
        expect (received (61), "with Key D held, C# is in D major and passes unchanged");
        expect (! received (60), "C# must not snap to C: the Key input moved the root");
        expect (! received (62), "the Key note itself must never reach MIDI Out");

        graph.releaseResources();

        model.removeNode (4);
        model.removeNode (3);
        expect (graph.getNumNodes() == nodesBefore,
                "removing the ScaleFit node removes its hidden side inputs and edge taps too");
    }

    void runMidiSplitterWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        NodeDescriptor roll;
        roll.id = 1;
        roll.kind = NodeKind::PianoRoll;
        roll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (roll);
        // From block 1: block 0 carries each edge's CC 123.
        model.setPianoRollPattern (1, { { 48, 0.25, 1.0, 1.0f }, { 72, 0.25, 1.0, 1.0f } }, 8.0);

        const auto nodesBefore = model.getAudioProcessorGraph().getNumNodes();

        NodeDescriptor splitter;
        splitter.id = 2;
        splitter.kind = NodeKind::MidiSplitter;
        nodeKindTraits (NodeKind::MidiSplitter).buildDescriptor (splitter);
        model.addNode (splitter);
        expectEquals (model.getAudioProcessorGraph().getNumNodes(), nodesBefore + 3,
                      "the main node plus one hidden node per output");

        const auto addReceiver = [&] (NodeId id)
        {
            NodeDescriptor desc;
            desc.id = id;
            desc.kind = NodeKind::PluginInstance;
            desc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
            auto instance = std::make_unique<MidiRecordingPlugin>();
            auto* raw = instance.get();
            model.addPluginNode (desc, std::move (instance));
            return raw;
        };
        auto* low = addReceiver (3);
        auto* high = addReceiver (4);

        expect (model.connect (1, 1, 2, MidiSplitterProcessor::midiInPortId) != invalidEdgeId);
        expect (model.connect (2, 1, 3, 1) != invalidEdgeId, "Out 1 connects");
        expect (model.connect (2, 2, 4, 1) != invalidEdgeId, "Out 2 connects");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);
        for (int block = 0; block < 2; ++block)
        {
            juce::MidiBuffer midi;
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        const auto got = [] (const MidiRecordingPlugin* r, int pitch)
        {
            return std::find (r->receivedPitches.begin(), r->receivedPitches.end(), pitch) != r->receivedPitches.end();
        };
        expect (got (low, 48) && ! got (low, 72), "Out 1 (below the C3 split) gets 48 only");
        expect (got (high, 72) && ! got (high, 48), "Out 2 gets 72 only");

        graph.releaseResources();

        model.removeNode (4);
        model.removeNode (3);
        model.removeNode (2);
        expect (graph.getNumNodes() == nodesBefore, "removing the splitter removes its hidden outputs and edge taps too");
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

    // Trigger In is live-wired through the real graph.
    // A trigger only arms; the grid boundary commits.
    // Pulse at beat 0.25, B starts at beat 1.0.
    void runMidiSwitchTriggerWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);   // samplesPerBeat = 800, block = 200 samples.

        NodeDescriptor sourceA;
        sourceA.id = 1;
        sourceA.kind = NodeKind::PianoRoll;
        sourceA.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceA);
        model.setPianoRollPattern (1, { { 60, 0.0, 4.0, 1.0f } }, 8.0);

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PianoRoll;
        sourceB.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceB);
        // Starts at beat 1.0, where the switch commits.
        model.setPianoRollPattern (2, { { 72, 1.0, 4.0, 1.0f } }, 8.0);

        NodeDescriptor triggerSource;
        triggerSource.id = 3;
        triggerSource.kind = NodeKind::PianoRoll;
        triggerSource.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (triggerSource);
        // Only timing matters. Arms step 1 early.
        model.setPianoRollPattern (3, { { 1, 0.25, 0.1, 1.0f } }, 8.0);

        NodeDescriptor midiSwitch;
        midiSwitch.id = 4;
        midiSwitch.kind = NodeKind::MidiSwitch;
        midiSwitch.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        midiSwitch.ports.push_back ({ MidiSwitchOutputProcessor::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
        model.addNode (midiSwitch);
        model.setMidiSwitchState (4, MidiSwitchMode::Trigger, 1, 1, { { 1, 1 }, { 2, 1 } }, {});

        NodeDescriptor receiverDesc;
        receiverDesc.id = 5;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeA = model.connect (1, 1, 4, 1);                                     // source A -> In 1.
        const auto edgeB = model.connect (2, 1, 4, 2);                                     // source B -> In 2.
        const auto edgeTrigger = model.connect (3, 1, 4, MidiSwitchOutputProcessor::triggerInPortId);   // trigger source -> Trigger In.
        const auto edgeOut = model.connect (4, 3, 5, 1);                                   // MidiSwitch Out -> receiver.
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeTrigger != invalidEdgeId && edgeOut != invalidEdgeId,
               "every edge, including the one into the dedicated Trigger In port, should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: A's note passes; no trigger yet.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "source A's note should pass through before any trigger fires");

        // Block 1: the pulse arms step 1 only.
        // It must not switch before the grid boundary.
        receiver->receivedPitches.clear();
        receiver->receivedNoteOffPitches.clear();
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);

        auto* switchProc = dynamic_cast<MidiSwitchOutputProcessor*> (model.getLiveProcessor (4));
        expect (switchProc != nullptr, "the MidiSwitch node should have a live output processor");
        expectEquals (switchProc->getActiveInput(), (PortId) 1, "arming must not switch before the next grid boundary");

        // Blocks 2-3: [0.5, 1.0), waiting for the boundary.
        for (int b = 0; b < 2; ++b)
        {
            juce::MidiBuffer midi;
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        // Beat 1.0 committed, forcing pitch 60's note-off.
        expectEquals (switchProc->getActiveInput(), (PortId) 2, "the armed step should commit exactly on the next grid boundary");
        expect (std::find (receiver->receivedNoteOffPitches.begin(), receiver->receivedNoteOffPitches.end(), 60)
                != receiver->receivedNoteOffPitches.end(),
               "switching away from input 1 must force a note-off for its still-sounding pitch 60");

        // Block 4: B's note-on is captured.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 72)
                != receiver->receivedPitches.end(),
               "after the trigger commits, input 2 (source B, pitch 72) should now be passed through");

        graph.releaseResources();
    }

    // AudioSwitch counterpart, proving live channel-range wiring.
    // The sink records sample 0, so run extra blocks.
    // That lets the ~6-sample crossfade settle.
    void runAudioSwitchWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);

        NodeDescriptor sourceA;
        sourceA.id = 1;
        sourceA.kind = NodeKind::PluginInstance;
        sourceA.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addPluginNode (sourceA, std::make_unique<ConstantAudioSource> (0.6f));

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PluginInstance;
        sourceB.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addPluginNode (sourceB, std::make_unique<ConstantAudioSource> (-0.3f));

        NodeDescriptor audioSwitch;
        audioSwitch.id = 3;
        audioSwitch.kind = NodeKind::AudioSwitch;
        audioSwitch.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In, 2 });
        audioSwitch.ports.push_back ({ 2, "Audio In 2", PortKind::Audio, PortDirection::In, 2 });
        audioSwitch.ports.push_back ({ AudioSwitchProcessor::audioOutPortId, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        audioSwitch.ports.push_back ({ AudioSwitchProcessor::triggerInPortId, "Trigger In", PortKind::Midi, PortDirection::In, 0 });
        model.addNode (audioSwitch);
        // 1/4 bar grid, Manual mode.
        model.setAudioSwitchState (3, AudioSwitchMode::Manual, 1, 4, {}, {});

        NodeDescriptor sinkDesc;
        sinkDesc.id = 4;
        sinkDesc.kind = NodeKind::PluginInstance;
        sinkDesc.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::In, 2 });
        auto sinkInstance = std::make_unique<AudioCaptureSink>();
        auto* sink = sinkInstance.get();
        model.addPluginNode (sinkDesc, std::move (sinkInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);                                        // source A -> AudioSwitch In 1.
        const auto edgeB = model.connect (2, 1, 3, 2);                                        // source B -> AudioSwitch In 2.
        const auto edgeOut = model.connect (3, AudioSwitchProcessor::audioOutPortId, 4, 1);   // AudioSwitch Out -> sink.
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges (two distinct audio sources into two different AudioSwitch inputs, "
               "plus its own Audio Out into a sink) should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (2, 200);
        juce::MidiBuffer midi;

        // First sound snaps to input 1, no fade.
        graph.processBlock (buffer, midi);
        model.getTransportState().advance (200);
        expect (! sink->lastSamples.empty(), "the sink should have received a block");
        expectWithinAbsoluteError (sink->lastSamples[0], 0.6f, 0.02f,
                                   "before any switch, input 1 (source A) should be the one passed through");
        expect (std::abs (sink->lastSamples[0] - (-0.3f)) > 0.02f,
               "source B's value must not appear before the switch - only one input is ever active at a time");

        // Switch lands on the next block's boundary.
        model.queueAudioSwitchInput (3, 2);

        for (int i = 0; i < 4; ++i)
        {
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        expectWithinAbsoluteError (sink->lastSamples[0], -0.3f, 0.02f,
                                   "well after the switch lands, input 2 (source B) should now be passed through");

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

    // Meter passes audio bit for bit.
    // Checks ports, processor mapping and edge taps together.
    void runMeterNodePassthroughTest()
    {
        GraphModel model;

        NodeDescriptor sourceDesc;
        sourceDesc.id = 1;
        sourceDesc.kind = NodeKind::PluginInstance;
        sourceDesc.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        constexpr float amplitude = 0.6f;
        model.addPluginNode (sourceDesc, std::make_unique<ConstantAudioSource> (amplitude));

        model.addNode (makeMeterNode (2));

        NodeDescriptor sinkDesc;
        sinkDesc.id = 3;
        sinkDesc.kind = NodeKind::PluginInstance;
        sinkDesc.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::In, 2 });
        auto sinkInstance = std::make_unique<AudioCaptureSink>();
        auto* sink = sinkInstance.get();
        model.addPluginNode (sinkDesc, std::move (sinkInstance));

        const auto inEdge = model.connect (1, 1, 2, 1);    // source -> Meter.In.
        const auto outEdge = model.connect (2, 2, 3, 1);   // Meter.Out -> sink.
        expect (inEdge != invalidEdgeId && outEdge != invalidEdgeId, "both edges should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        // Several blocks let tap ballistics settle.
        for (int i = 0; i < 40; ++i)
            graph.processBlock (buffer, midi);

        expect (! sink->lastSamples.empty(), "the sink should have received a block");
        expectWithinAbsoluteError (sink->lastSamples[0], amplitude, 0.02f,
                                   "audio must pass through the Meter node completely unchanged - MeterProcessor "
                                   "is a spy, never a transform (see NodeKindTraits::createProcessor)");

        expectWithinAbsoluteError (model.getEdgeLevel (inEdge), amplitude, 0.02f,
                                   "the Meter node's input edge should report the real peak flowing into it");
        expectWithinAbsoluteError (model.getEdgeRmsLevel (inEdge), amplitude, 0.02f,
                                   "and its RMS too - a constant-DC source has peak == RMS by construction");

        graph.releaseResources();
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

    // Envelope 0 ms Attack into Coarse Tune.
    // Delivery runs after processBlock, so one pass lags.
    // Measures samples until the modulated value lands.
    juce::int64 firstModulatedSampleForSubBlock (int subBlock)
    {
        constexpr double sampleRate = 44100.0;
        constexpr int deviceBuffer = 882;
        constexpr float coarseThreshold = 12.0f;   // half the +-24 semitone range.

        GraphModel model;
        model.getTransportState().setSampleRate (sampleRate);
        model.getTransportState().setTempo (60.0);   // 1 beat == 44100 samples.

        // PianoRoll sends the Note On from inside the graph.
        NodeDescriptor pianoRoll;
        pianoRoll.id = 1;
        pianoRoll.kind = NodeKind::PianoRoll;
        pianoRoll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (pianoRoll);
        model.setPianoRollPattern (1, { { 60, 0.0, 0.5, 1.0f } }, 8.0);   // note at beat 0, sample 0.

        model.addNode (makeEnvelopeNode (2));
        model.setParam (2, EnvelopeProcessor::attackMsParamId, 0.0f);   // instant-on.
        model.setParam (2, EnvelopeProcessor::sustainLevelParamId, 1.0f);   // sits at 1.0 while held.

        model.addNode (makeOscillatorNodeWithCoarseTune (3));

        const auto controlPort = model.setControlTarget (3, OscillatorProcessor::coarseTuneParamId, true);
        expect (controlPort.has_value(), "setControlTarget on Coarse Tune should succeed");
        if (! controlPort.has_value())
            return -1;

        const auto modEdge = model.connect (2, EnvelopeProcessor::modOutPortId, 3, controlPort->id);
        expect (modEdge != invalidEdgeId, "the Envelope Mod Out -> Coarse Tune Control edge should connect");
        model.setEdgeUnipolar (modEdge, true);
        model.setEdgeAmount (modEdge, 1.0f);

        juce::ignoreUnused (model.connect (1, 1, 2, 2));   // PianoRoll MIDI Out -> Envelope Retrigger.
        juce::ignoreUnused (model.connect (1, 1, 3, 1));   // PianoRoll MIDI Out -> Oscillator MIDI In.

        model.setParam (3, OscillatorProcessor::coarseTuneParamId, 0.0f);   // base.

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, deviceBuffer);
        graph.prepareToPlay (sampleRate, deviceBuffer);

        juce::AudioBuffer<float> buffer (2, deviceBuffer);
        buffer.clear();

        juce::int64 elapsed = 0;
        juce::int64 firstModulated = -1;

        for (int offset = 0; offset < deviceBuffer; offset += subBlock)
        {
            const int n = juce::jmin (subBlock, deviceBuffer - offset);
            juce::AudioBuffer<float> slice (buffer.getArrayOfWritePointers(), 2, offset, n);
            juce::MidiBuffer midi;

            graph.processBlock (slice, midi);
            model.getTransportState().advance (n);
            model.getModulationRouter().deliverBlock();
            elapsed += n;

            const auto live = model.getModulationRouter().tryGetLiveValue (3, OscillatorProcessor::coarseTuneParamId);
            if (firstModulated < 0 && live.has_value() && *live > coarseThreshold)
                firstModulated = elapsed;
        }

        graph.releaseResources();
        return firstModulated;
    }

    void runSubBlockModulationLatencyTest()
    {
        const auto subBlocked = firstModulatedSampleForSubBlock (128);
        const auto whole = firstModulatedSampleForSubBlock (882);

        expect (subBlocked > 0 && subBlocked <= 128,
                "subdivided at 128, the modulated Coarse Tune must land within one sub-block of the note");
        expectEquals (whole, (juce::int64) 882,
                      "not subdivided, the same modulation only lands after the whole device buffer");
        expect (whole > subBlocked,
                "subdivision is what shrank the stale-render window - not an artifact of the measurement");
    }

    // Two knobs on one Macro drive two targets.
    // Covers per-(node, port) source cells and add/remove.
    void runMacroModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        NodeDescriptor macro;
        macro.id = 1;
        macro.kind = NodeKind::Macro;
        // false is sumsWiderSources, irrelevant for Control.
        macro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                  false, -1.0f, 1.0f });
        macro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (macro);

        // Grow via the real API to cover cell wiring.
        const auto grown = model.addMacroKnob (1);
        expect (grown.has_value(), "growing a second knob should succeed");
        expectEquals ((int) grown->port.id, 2, "the grown knob should take port id 2");

        // Identical linear targets isolate knob differences.
        model.addNode (makeGainNodeWithParam (2, { 0.0f, 1.0f }, false));
        model.addNode (makeGainNodeWithParam (3, { 0.0f, 1.0f }, false));

        const auto portA = model.setControlTarget (2, 1, true);
        const auto portB = model.setControlTarget (3, 1, true);
        expect (portA.has_value() && portB.has_value(), "both targets should accept a Control port");

        const auto edgeA = model.connect (1, MacroProcessor::portIdForKnob (1), 2, portA->id);
        const auto edgeB = model.connect (1, MacroProcessor::portIdForKnob (2), 3, portB->id);
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId,
                "each knob's own Control Out should wire into its own target");

        model.setEdgeAmount (edgeA, 1.0f);
        model.setEdgeAmount (edgeB, 1.0f);

        // Base 0, so knob values show as deltas.
        model.setParam (2, 1, 0.0f);
        model.setParam (3, 1, 0.0f);

        // Different values catch a single shared cell.
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 1.0f);
        model.setParam (1, MacroProcessor::paramIdForKnob (2), 0.0f);

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        const auto liveA = model.getModulationRouter().tryGetLiveValue (2, 1);
        const auto liveB = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (liveA.has_value() && liveB.has_value(), "both modulated targets should report a live value");
        if (! (liveA.has_value() && liveB.has_value()))
            return;

        expect (*liveA > *liveB + 0.2f,
                "knob 1 at full and knob 2 at zero must drive their own targets to clearly different values - "
                "one shared cell per node would make these equal");

        // Swapping knobs must swap targets.
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 0.0f);
        model.setParam (1, MacroProcessor::paramIdForKnob (2), 1.0f);
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        const auto swappedA = model.getModulationRouter().tryGetLiveValue (2, 1);
        const auto swappedB = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (swappedA.has_value() && swappedB.has_value(), "both targets should still report a live value");
        if (! (swappedA.has_value() && swappedB.has_value()))
            return;

        expect (*swappedB > *swappedA + 0.2f, "swapping the two knobs' values must swap their targets' values");

        // Removing knob 1 renumbers 2, dropping both edges.
        expect (model.removeMacroKnob (1, 1), "removing knob 1 should succeed");
        expect (! model.containsEdge (edgeA), "the removed knob's own edge must be dropped");
        expect (! model.containsEdge (edgeB), "the renumbered knob's edge must be dropped too, not left mis-routed");
        expect (! model.removeMacroKnob (1, 1), "the last remaining knob must not be removable");

        model.getAudioProcessorGraph().releaseResources();
    }

    void runLogarithmicModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        // Log target plus identical-range linear target.
        model.addNode (makeGainNodeWithParam (1, { 20.0f, 20000.0f }, true));
        model.addNode (makeGainNodeWithParam (2, { 20.0f, 20000.0f }, false));
        model.addNode (makeLfoNode (3));

        const auto logPort = model.setControlTarget (1, 1, true);
        const auto linPort = model.setControlTarget (2, 1, true);
        expect (logPort.has_value() && linPort.has_value(), "setControlTarget should succeed on both targets");

        const auto logEdge = model.connect (3, 1, 1, logPort->id);
        const auto linEdge = model.connect (3, 1, 2, linPort->id);
        expect (logEdge != invalidEdgeId && linEdge != invalidEdgeId, "both Control edges should connect");

        model.setEdgeAmount (logEdge, 0.5f);
        model.setEdgeAmount (linEdge, 0.5f);

        // Pin the LFO's output cell directly, for determinism.
        // One sample takes deliverBlock's single-value path.
        auto* lfoCell = model.getModulationRouter().getOrCreateSourceValueCell (3, 1);
        lfoCell->samples[0] = 1.0f;
        lfoCell->numSamples = 1;

        // Two very different bases within range.
        const float baseLow = 100.0f;
        const float baseHigh = 1000.0f;

        model.setParam (1, 1, baseLow);
        model.setParam (2, 1, baseLow);
        model.getModulationRouter().deliverBlock();
        const auto logLow = model.getModulationRouter().tryGetLiveValue (1, 1);
        const auto linLow = model.getModulationRouter().tryGetLiveValue (2, 1);

        model.setParam (1, 1, baseHigh);
        model.setParam (2, 1, baseHigh);
        model.getModulationRouter().deliverBlock();
        const auto logHigh = model.getModulationRouter().tryGetLiveValue (1, 1);
        const auto linHigh = model.getModulationRouter().tryGetLiveValue (2, 1);

        expect (logLow.has_value() && logHigh.has_value() && linLow.has_value() && linHigh.has_value(),
                "every param with an active route should report a live value");
        if (! (logLow.has_value() && logHigh.has_value() && linLow.has_value() && linHigh.has_value()))
            return;

        // Log target: modulated/base ratio is base-independent.
        const float logRatioLow = *logLow / baseLow;
        const float logRatioHigh = *logHigh / baseHigh;
        expect (std::abs (logRatioLow - logRatioHigh) < 0.01f,
                "a logarithmic target's modulated/base ratio should be independent of the base value - "
                "modulation depth is a consistent percentage of the knob, not a fixed linear amount");

        // Linear target: the additive delta is constant instead.
        const float linDeltaLow = *linLow - baseLow;
        const float linDeltaHigh = *linHigh - baseHigh;
        expect (std::abs (linDeltaLow - linDeltaHigh) < 1.0f,
                "a non-logarithmic target's modulated-minus-base delta should stay constant across different "
                "base values, same as before this fix existed");

        // The log target's raw delta must not be constant.
        const float logDeltaLow = *logLow - baseLow;
        const float logDeltaHigh = *logHigh - baseHigh;
        expect (std::abs (logDeltaLow - logDeltaHigh) > 100.0f,
                "a logarithmic target's raw delta should differ substantially between a low and a high base - "
                "otherwise this test wouldn't actually be distinguishing the new behaviour from the old");
    }

    /**
        deliverBlock() must resolve a true per-sample curve.
        Interpolating block ends would flatten mid-block swings.
        Uses ModulationRouter alone with RecordingParamTarget.
    */
    void runPerSampleModulationRampTest()
    {
        // Scenario 1: half-sine bump, 0 at both ends.
        // Only per-sample delivery reproduces the peak.
        {
            ModulationRouter router;
            RecordingParamTarget target;

            constexpr int numSamples = 32;
            auto* srcCell = router.getOrCreateSourceValueCell (1, 1);
            for (int s = 0; s < numSamples; ++s)
                srcCell->samples[(size_t) s] = std::sin (juce::MathConstants<float>::pi * (float) s / (float) (numSamples - 1));
            srcCell->numSamples = numSamples;

            auto* baseCell = router.getOrCreateBaseValueCell (2, 1);
            baseCell->store (0.0f, std::memory_order_relaxed);

            ModulationSnapshot snap;
            snap.count = 1;
            snap.routes[0].target.nativeTarget = &target;
            snap.routes[0].target.nativeParamId = 1;
            snap.routes[0].sourceValue = srcCell;
            snap.routes[0].baseValue = baseCell;
            snap.routes[0].amount = 1.0f;
            snap.routes[0].targetRange = { -1.0f, 1.0f };
            snap.routes[0].logarithmic = false;
            router.publish (std::move (snap));

            router.deliverBlock();

            expect (target.rampCalls.size() == 1,
                    "a genuinely-varying source should resolve via the per-sample ramp path exactly once");
            expect (target.scalarCalls.empty(),
                    "a genuinely-varying source should NOT also take the cheap single-value fallback path");

            if (target.rampCalls.size() == 1)
            {
                const auto& ramp = target.rampCalls[0];
                expect ((int) ramp.size() == numSamples, "the delivered ramp should cover the whole block");

                if ((int) ramp.size() == numSamples)
                {
                    expectWithinAbsoluteError (ramp[0], 0.0f, 0.01f, "the ramp's first sample should match the source's own (near-zero)");
                    expectWithinAbsoluteError (ramp[(size_t) numSamples - 1], 0.0f, 0.01f, "the ramp's last sample should match the source's own (near-zero)");
                    expect (ramp[(size_t) numSamples / 2] > 0.9f,
                            "the ramp's MIDDLE sample must reflect the source's real peak, not a flat interpolation "
                            "between two near-zero endpoints - this is the assertion a block-final-only or "
                            "endpoint-interpolated implementation would fail");
                }
            }
        }

        // Scenario 2: constant source takes the single-value path.
        {
            ModulationRouter router;
            RecordingParamTarget target;

            auto* srcCell = router.getOrCreateSourceValueCell (1, 1);
            srcCell->samples[0] = 0.5f;
            srcCell->numSamples = 1;

            auto* baseCell = router.getOrCreateBaseValueCell (2, 1);
            baseCell->store (0.0f, std::memory_order_relaxed);

            ModulationSnapshot snap;
            snap.count = 1;
            snap.routes[0].target.nativeTarget = &target;
            snap.routes[0].target.nativeParamId = 1;
            snap.routes[0].sourceValue = srcCell;
            snap.routes[0].baseValue = baseCell;
            snap.routes[0].amount = 1.0f;
            snap.routes[0].targetRange = { -1.0f, 1.0f };
            snap.routes[0].logarithmic = false;
            router.publish (std::move (snap));

            router.deliverBlock();

            expect (target.rampCalls.empty(),
                    "a flat/constant-for-the-block source should NOT pay for full per-sample resolution");
            expect (target.scalarCalls.size() == 1,
                    "a flat/constant-for-the-block source should resolve via the cheap single-value path exactly once");
            if (target.scalarCalls.size() == 1)
                expectWithinAbsoluteError (target.scalarCalls[0], 0.5f, 0.001f,
                                           "the cheap path's resolved value should match this class's original formula");
        }
    }

    // Extrapolation estimates the source's next block.
    // It needs one block of history and movement.
    void runModulationExtrapolationTest()
    {
        constexpr int numSamples = 32;
        constexpr float slope = 0.001f;   // small, so nothing clips at targetRange { -1, 1 }.

        ModulationRouter router;
        RecordingParamTarget target;

        auto* srcCell = router.getOrCreateSourceValueCell (1, 1);
        auto* baseCell = router.getOrCreateBaseValueCell (2, 1);
        baseCell->store (0.0f, std::memory_order_relaxed);

        auto publishRoute = [&]
        {
            ModulationSnapshot snap;
            snap.count = 1;
            snap.routes[0].target.nativeTarget = &target;
            snap.routes[0].target.nativeParamId = 1;
            snap.routes[0].sourceValue = srcCell;
            snap.routes[0].baseValue = baseCell;
            snap.routes[0].amount = 1.0f;
            snap.routes[0].targetRange = { -1.0f, 1.0f };   // depthScale * length is 1: delivered equals predicted.
            snap.routes[0].sourceRange = { -1.0f, 1.0f };
            router.publish (std::move (snap));
        };

        auto fillBlock = [&] (float startValue)
        {
            for (int s = 0; s < numSamples; ++s)
                srcCell->samples[(size_t) s] = startValue + slope * (float) s;
            srcCell->numSamples = numSamples;
        };

        // Block 1: ramp from 0. No history, delivered raw.
        fillBlock (0.0f);
        publishRoute();
        router.deliverBlock();
        expect (target.rampCalls.size() == 1, "block 1 resolves per-sample (a moving source)");
        if (target.rampCalls.size() == 1)
        {
            expectWithinAbsoluteError (target.rampCalls[0][0], 0.0f, 1e-5f,
                                       "block 1 has no history, so its first sample is the source's own");
            expectWithinAbsoluteError (target.rampCalls[0][(size_t) numSamples - 1], slope * (float) (numSamples - 1), 1e-5f,
                                       "block 1's last sample is the source's own too - no extrapolation on the first block");
        }

        // Block 2: same slope, continuing from block 1.
        target.rampCalls.clear();
        const float block2Start = slope * (float) numSamples;
        fillBlock (block2Start);
        publishRoute();
        router.deliverBlock();
        expect (target.rampCalls.size() == 1, "block 2 resolves per-sample");
        if (target.rampCalls.size() == 1)
        {
            // `pred[s] = 2*cur[s] - prev[s]`, block 3's samples.
            const float expectedFirst = 2.0f * block2Start;
            const float expectedLast = 2.0f * block2Start + slope * (float) (numSamples - 1);
            expectWithinAbsoluteError (target.rampCalls[0][0], expectedFirst, 1e-4f,
                                       "block 2 delivers a one-block-ahead extrapolation (2*cur - prev), leading the source");
            expectWithinAbsoluteError (target.rampCalls[0][(size_t) numSamples - 1], expectedLast, 1e-4f,
                                       "the whole extrapolated block leads by exactly one block");
        }

        // Block 3: flat. Extrapolating a hold would overshoot.
        target.rampCalls.clear();
        target.scalarCalls.clear();
        for (int s = 0; s < numSamples; ++s)
            srcCell->samples[(size_t) s] = 0.5f;
        srcCell->numSamples = numSamples;
        publishRoute();
        router.deliverBlock();
        const float delivered = ! target.scalarCalls.empty() ? target.scalarCalls.back()
                              : (! target.rampCalls.empty() ? target.rampCalls.back().back() : -999.0f);
        expectWithinAbsoluteError (delivered, 0.5f, 1e-4f,
                                   "a flat block is delivered as-is - no extrapolation of a hold");
    }

    void runMidiModulationRoutingTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        // MIDI mappings target params directly, without ports.
        model.addNode (makeGainNodeWithParam (1, { 0.0f, 5.0f }, false));

        constexpr uint32_t mappingId = 42;
        const float base = 2.0f;
        model.setParam (1, 1, base);

        GraphModel::MidiModulationRoute route;
        route.mappingId = mappingId;
        route.targetNodeId = 1;
        route.targetParamId = 1;
        route.amount = 1.0f;
        route.unipolar = true;
        model.setMidiModulationRoutes ({ route });

        // Full-scale CC as a bipolar +1.0.
        model.getModulationRouter().getOrCreateMidiHeldValueCell (mappingId)->store (1.0f, std::memory_order_release);
        model.getModulationRouter().deliverBlock();

        const auto live = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (live.has_value(), "a target with an active MIDI route should report a live value");
        if (! live.has_value())
            return;

        // Unipolar: base 2 plus 5, clamped to range.
        expectWithinAbsoluteError (*live, 5.0f, 0.01f,
                                   "unipolar amount=1.0 at full-scale MIDI input should push the target to its "
                                   "max, clamped from base(2.0) + 1.0*5.0 = 7.0");

        // CC 0 under unipolar contributes nothing.
        model.getModulationRouter().getOrCreateMidiHeldValueCell (mappingId)->store (-1.0f, std::memory_order_release);
        model.getModulationRouter().deliverBlock();
        const auto liveAtZero = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveAtZero.has_value());
        if (liveAtZero.has_value())
            expectWithinAbsoluteError (*liveAtZero, base, 0.01f,
                                       "a zero-scale MIDI input under unipolar remap should leave the target at "
                                       "its base value");
    }

    void runMidiModulationBaseCellRefreshTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        model.addNode (makeGainNodeWithParam (1, { 0.0f, 5.0f }, false));

        constexpr uint32_t mappingId = 7;
        GraphModel::MidiModulationRoute route;
        route.mappingId = mappingId;
        route.targetNodeId = 1;
        route.targetParamId = 1;
        route.amount = 0.0f;   // inert: tests base-cell refresh only.
        model.setMidiModulationRoutes ({ route });

        model.setParam (1, 1, 1.0f);
        model.getModulationRouter().deliverBlock();
        const auto liveAtOne = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveAtOne.has_value() && std::abs (*liveAtOne - 1.0f) < 0.01f,
                "with amount 0, the live value should equal whatever base setParam just set");

        // MIDI-mapped targets must refresh the base cell too.
        model.setParam (1, 1, 4.0f);
        model.getModulationRouter().deliverBlock();
        const auto liveAtFour = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveAtFour.has_value() && std::abs (*liveAtFour - 4.0f) < 0.01f,
                "setParam must refresh the base cell for a MIDI-mapped target even with no mappedControlPort, or "
                "this would read the STALE base (1.0) instead of the new one (4.0)");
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

    void runSetGroupParamExposedTest()
    {
        GraphModel model;

        NodeDescriptor group;
        group.id = 1;
        group.kind = NodeKind::Group;
        model.addNode (group);

        model.addNode (makeGainNode (2, 0, 0));
        model.setNodeParentGroup (2, 1);

        model.addNode (makeGainNode (3, 0, 0));   // never reparented, stays at root.

        expect (! model.setGroupParamExposed (999, 1, true).has_value(), "an unknown node should be rejected");
        expect (! model.setGroupParamExposed (2, 999, true).has_value(), "an unknown param should be rejected");
        expect (! model.setGroupParamExposed (3, 1, true).has_value(),
               "a node with no parent Group should be rejected - nothing to expose onto");

        const auto mirror = model.setGroupParamExposed (2, 1, true);
        expect (mirror.has_value(), "exposing a valid member param should succeed");
        expect (model.getNodeDescriptor (2)->params[0].exposedToGroup,
               "the source param should be flagged exposedToGroup");
        expectEquals (model.getNodeDescriptor (1)->params.size(), (size_t) 1,
                      "the Group should now carry exactly one mirrored param");
        expectEquals (model.getNodeDescriptor (1)->params[0].id, mirror->id,
                      "the returned mirror should match the Group's own copy");
        expect (model.getNodeDescriptor (1)->params[0].groupExposedFromNode == (NodeId) 2
                    && model.getNodeDescriptor (1)->params[0].groupExposedFromParam == (uint32_t) 1,
               "the mirror should point back at the real source node/param");
        expect (! model.getNodeDescriptor (1)->params[0].mappedControlPort.has_value(),
               "a fresh mirror is never automatically a modulation target just because its source might be one - "
               "the two are independent surfaces, each needing its own explicit setControlTarget call (see "
               "runGroupExposedParamModulationTest for the mirror actually becoming one and delivering)");
        expectEquals (model.getNodeDescriptor (1)->params[0].defaultValue, 0.8f,
                      "the mirror should start at the source's current value");

        expect (! model.setGroupParamExposed (2, 1, true).has_value(),
               "re-enabling an already-exposed param should be rejected, not silently succeed twice");

        // Writing the mirror redirects down to the real source...
        model.setParam (1, mirror->id, 0.25f);
        expectEquals (model.getNodeDescriptor (2)->params[0].defaultValue, 0.25f,
                      "writing the Group's mirrored knob should redirect down to the real source");
        expectEquals (model.getNodeDescriptor (1)->params[0].defaultValue, 0.25f,
                      "the mirror's own cosmetic copy should agree with the source it just drove");

        // ...and writing the original forward-syncs back into the mirror.
        model.setParam (2, 1, 0.6f);
        expectEquals (model.getNodeDescriptor (1)->params[0].defaultValue, 0.6f,
                      "dragging the original knob directly should still forward-sync into the Group's mirror");

        // Nested exposure: re-expose the mirror one level up.
        NodeDescriptor outerGroup;
        outerGroup.id = 4;
        outerGroup.kind = NodeKind::Group;
        model.addNode (outerGroup);
        model.setNodeParentGroup (1, 4);

        const auto outerMirror = model.setGroupParamExposed (1, mirror->id, true);
        expect (outerMirror.has_value(), "re-exposing a Group's own mirrored param to its outer Group should succeed");
        expect (model.getNodeDescriptor (4)->params[0].groupExposedFromNode == (NodeId) 1,
               "the outer mirror should point at the inner Group as its immediate source");

        model.setParam (4, outerMirror->id, 0.9f);
        expectEquals (model.getNodeDescriptor (2)->params[0].defaultValue, 0.9f,
                      "writing the outermost mirror should chain all the way down to the real source");
        expectEquals (model.getNodeDescriptor (1)->params[0].defaultValue, 0.9f,
                      "the middle Group's own mirror should also end up in sync after the chained write");

        // Disable, back on the original member.
        const auto removed = model.setGroupParamExposed (2, 1, false);
        expect (removed.has_value(), "un-exposing a param should succeed");
        expect (! model.getNodeDescriptor (2)->params[0].exposedToGroup,
               "the source param's exposedToGroup flag should be cleared");
        expect (model.getNodeDescriptor (1)->params.empty(),
               "the mirror should be removed from the (immediate) parent Group");

        expect (! model.setGroupParamExposed (2, 1, false).has_value(),
               "re-disabling an already-un-exposed param should be rejected, not silently succeed twice");
    }

    // A Control edge onto a Group mirror delivers through.
    // A Macro knob drives the member Gain.
    void runGroupExposedParamModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        NodeDescriptor macro;
        macro.id = 1;
        macro.kind = NodeKind::Macro;
        // false is sumsWiderSources, irrelevant for Control.
        macro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                  false, -1.0f, 1.0f });
        macro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (macro);

        NodeDescriptor group;
        group.id = 2;
        group.kind = NodeKind::Group;
        model.addNode (group);

        model.addNode (makeGainNodeWithParam (3, { 0.0f, 1.0f }, false));
        model.setNodeParentGroup (3, 2);

        const auto mirror = model.setGroupParamExposed (3, 1, true);
        expect (mirror.has_value(), "exposing the member's param onto the Group should succeed");

        // "mod" on the MIRROR mints a port on the Group.
        const auto mirrorPort = model.setControlTarget (2, mirror->id, true);
        expect (mirrorPort.has_value(), "the mirror's own param should accept a Control port, same as any other");
        expect (model.getNodeDescriptor (3)->params[0].mappedControlPort == std::nullopt,
               "the real source's own param must stay un-mapped - the mirror's port is a separate surface");

        const auto edge = model.connect (1, MacroProcessor::portIdForKnob (1), 2, mirrorPort->id);
        expect (edge != invalidEdgeId, "the Macro's Control Out should connect straight onto the Group's own mirrored port");

        model.setEdgeAmount (edge, 1.0f);
        model.setParam (3, 1, 0.0f);          // base at range minimum.
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 1.0f);   // knob at max.

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // The route must reach the REAL node's cell.
        // Expected 0.5: bipolar depth sweeps half the range.
        const auto live = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (live.has_value(), "the real source should report a live modulated value");
        if (live.has_value())
            expectWithinAbsoluteError (*live, 0.5f, 0.05f,
                                       "a full-swing knob through the mirror's port should drive the real "
                                       "source exactly as far as the same edge would if wired directly onto "
                                       "the source's own Control-In port");

        // Dragging the mirror must refresh the source's base cell.
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 0.0f);   // knob to 0, base alone shows.
        model.setParam (2, mirror->id, 0.5f);                            // drag the MIRROR's knob.
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        const auto liveAfterMirrorDrag = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (liveAfterMirrorDrag.has_value(), "the real source should still report a live value after the mirror drag");
        if (liveAfterMirrorDrag.has_value())
            expectWithinAbsoluteError (*liveAfterMirrorDrag, 0.5f, 0.05f,
                                       "dragging the mirror's own knob must refresh the router's base cell for "
                                       "the REAL source, not just the mirror's cosmetic defaultValue - otherwise "
                                       "the modulated value would silently keep summing against a stale base");

        // Un-exposing must remove the mirror's port and edge.
        const auto removed = model.setGroupParamExposed (3, 1, false);
        expect (removed.has_value(), "un-exposing should still succeed with the mirror itself mapped");
        expect (! model.containsEdge (edge), "un-exposing should drop the edge wired into the mirror's own port");
        expect (model.getNodeDescriptor (2)->ports.empty(),
               "un-exposing should remove the mirror's own Control-In port from the Group too");

        model.getAudioProcessorGraph().releaseResources();
    }

    // Control boundary ports route modulation both ways.
    // One Macro crosses in, another crosses out.
    void runGroupBoundaryModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        // External Macro 1 -> Group.In -> member Gain 5.
        NodeDescriptor outerMacro;
        outerMacro.id = 1;
        outerMacro.kind = NodeKind::Macro;
        // false is sumsWiderSources, irrelevant for Control.
        outerMacro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                       false, -1.0f, 1.0f });
        outerMacro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (outerMacro);

        NodeDescriptor group;
        group.id = 2;
        group.kind = NodeKind::Group;
        group.ports.push_back ({ 1, "Ctrl In",  PortKind::Control, PortDirection::In,  0 });
        group.ports.push_back ({ 1, "Ctrl Out", PortKind::Control, PortDirection::Out, 0 });
        model.addNode (group);

        NodeDescriptor groupInput;
        groupInput.id = 3;
        groupInput.kind = NodeKind::GroupInput;
        groupInput.parentGroupId = 2;
        groupInput.ports.push_back ({ 1, "Ctrl In", PortKind::Control, PortDirection::Out, 0 });
        model.addNode (groupInput);

        NodeDescriptor groupOutput;
        groupOutput.id = 4;
        groupOutput.kind = NodeKind::GroupOutput;
        groupOutput.parentGroupId = 2;
        groupOutput.ports.push_back ({ 1, "Ctrl Out", PortKind::Control, PortDirection::In, 0 });
        model.addNode (groupOutput);

        model.addNode (makeGainNodeWithParam (5, { 0.0f, 1.0f }, false));
        model.setNodeParentGroup (5, 2);
        const auto memberPort = model.setControlTarget (5, 1, true);
        expect (memberPort.has_value(), "the member's param should accept a Control port");

        // Internal Macro 6 -> Group.Out -> external Gain 7.
        NodeDescriptor innerMacro;
        innerMacro.id = 6;
        innerMacro.kind = NodeKind::Macro;
        // false is sumsWiderSources, irrelevant for Control.
        innerMacro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                       false, -1.0f, 1.0f });
        innerMacro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (innerMacro);
        model.setNodeParentGroup (6, 2);

        model.addNode (makeGainNodeWithParam (7, { 0.0f, 1.0f }, false));   // external, root scope.
        const auto externalPort = model.setControlTarget (7, 1, true);
        expect (externalPort.has_value(), "the external target's param should accept a Control port");

        const auto crossingIn = model.connect (1, MacroProcessor::portIdForKnob (1), 2, 1);   // outer Macro -> Group.In.
        const auto innerLeg = model.connect (3, 1, 5, memberPort->id);                         // GroupInput -> member.
        const auto innerToOut = model.connect (6, MacroProcessor::portIdForKnob (1), 4, 1);    // inner Macro -> GroupOutput.
        const auto crossingOut = model.connect (2, 1, 7, externalPort->id);                    // Group.Out -> external.

        expect (crossingIn != invalidEdgeId && innerLeg != invalidEdgeId
                    && innerToOut != invalidEdgeId && crossingOut != invalidEdgeId,
               "every boundary-crossing and internal Control edge should connect - the same findPort()/"
               "portKindsCompatible check every other port kind already goes through, no Group- or "
               "Control-specific validation needed in connect()");

        model.setEdgeAmount (crossingIn, 1.0f);
        model.setEdgeAmount (crossingOut, 1.0f);
        model.setParam (5, 1, 0.0f);
        model.setParam (7, 1, 0.0f);
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 1.0f);   // outer knob at max.
        model.setParam (6, MacroProcessor::paramIdForKnob (1), 1.0f);   // inner knob at max.

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // 0.5 as above: bipolar depth sweeps half.
        const auto memberLive = model.getModulationRouter().tryGetLiveValue (5, 1);
        expect (memberLive.has_value(), "the member inside the group should report a live modulated value");
        if (memberLive.has_value())
            expectWithinAbsoluteError (*memberLive, 0.5f, 0.05f,
                                       "an external source crossing IN through Group.In's Control port must "
                                       "reach the member exactly as if wired directly onto it");

        const auto externalLive = model.getModulationRouter().tryGetLiveValue (7, 1);
        expect (externalLive.has_value(), "the external target outside the group should report a live modulated value");
        if (externalLive.has_value())
            expectWithinAbsoluteError (*externalLive, 0.5f, 0.05f,
                                       "an internal source crossing OUT through Group.Out's Control port must "
                                       "reach the external target exactly as if wired directly onto it");

        // A dead-end boundary port must drop, not crash.
        model.disconnect (innerLeg);
        expect (! model.containsEdge (innerLeg), "the inner leg should be gone after disconnect");
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();   // must not crash on dangling crossingIn.

        model.getAudioProcessorGraph().releaseResources();
    }

};

static GraphModelTests graphModelTests;

} // namespace loom
