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

    // Like makeGainNode, but with a caller-chosen range and
    // ParamDescriptor::logarithmic flag on param 1 - runLogarithmicModulationTest
    // uses this to exercise ModulationRouter's log-fraction math against a
    // param shaped like a real frequency knob (e.g. FilterProcessor::
    // cutoffParamId's 20..20000 range) without needing a live FilterProcessor,
    // since the router's own math never looks at the live processor's type,
    // only at ParamDescriptor::range/logarithmic. GainProcessor (the real
    // live processor NodeKind::Gain wires up) clamps whatever value it's
    // handed to its own [-60, 12] dB range internally - irrelevant here, since
    // this test reads the router's computed value back via tryGetLiveValue
    // rather than off the live processor.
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

    // Port ids match ProjectController::buildDescriptor's NodeKind::Meter
    // case exactly.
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

    // Port ids match ProjectController::buildDescriptor's NodeKind::FeedbackDelay
    // case exactly.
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

    // Port ids match ProjectController::buildDescriptor's NodeKind::Resampler
    // case exactly.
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

    // Port/param ids match ProjectController::buildDescriptor's NodeKind::Oscillator
    // case exactly.
    NodeDescriptor makeOscillatorNode (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Oscillator;
        d.canvasPosition = { 100.0f, 100.0f };
        d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        // sumsWiderSources = true - mirrors ProjectController::buildDescriptor's
        // real NodeKind::Oscillator case (see PortDescriptor::sumsWiderSources's
        // own comment): FM In is the one port with an approved "sum L+R"
        // decision behind it, so runOscillatorFmInSumsStereoSourceTest below
        // needs this fixture to match production's real descriptor shape.
        d.ports.push_back ({ 3, "FM In", PortKind::Audio, PortDirection::In, 1, /* sumsWiderSources */ true });
        return d;
    }

    // Port/param ids match ProjectController::buildDescriptor's NodeKind::Lfo
    // case exactly.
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

    // Port/param ids match ProjectController::buildDescriptor's
    // NodeKind::Envelope case. Only the subset the sub-block modulation
    // test actually touches is populated: the native unipolar [0,1] Mod Out
    // port, the MIDI Retrigger in, and the ADSR params it sets.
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

    // makeOscillatorNode (above) sets ports only. This variant also adds
    // the Coarse Tune param so setControlTarget can land a Control edge on
    // it - range and default match buildDescriptor's real Oscillator case.
    NodeDescriptor makeOscillatorNodeWithCoarseTune (NodeId id)
    {
        NodeDescriptor d = makeOscillatorNode (id);
        d.params.push_back ({ OscillatorProcessor::coarseTuneParamId, "Coarse Tune", 0.0f, { -24.0f, 24.0f }, true });
        return d;
    }

    // Test-only ParameterizedNode that just records whatever
    // ModulationRouter::deliverBlock() sends it - runPerSampleModulationRampTest
    // uses this to inspect the router's own resolution directly, without
    // needing a real live processor or graph: deliverBlock() only ever reads
    // a ModulationRoute's `target.nativeTarget` as a bare ParameterizedNode*,
    // so this stands in for one with no AudioProcessor/GraphModel wiring
    // required at all. setParamValueRamp copies its buffer (only valid for
    // the duration of the call, per ParameterizedNode.h's own comment)
    // rather than holding the pointer.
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

    // Mirrors the calling convention documented on ProjectState: validate and
    // assign the id via GraphModel, then mirror it into the tree.
    EdgeId connectBoth (GraphModel& model, ProjectState& state,
                        NodeId from, PortId fromPort, NodeId to, PortId toPort)
    {
        const auto id = model.connect (from, fromPort, to, toPort);
        if (id != invalidEdgeId)
            state.connect (id, from, fromPort, to, toPort);
        return id;
    }

    // M10: a minimal juce::AudioPluginInstance stub (same minimal override
    // set SandboxedPluginNode already establishes) that just records the
    // pitch of every note-on it receives - stands in for a real hosted
    // instrument so runPianoRollMidiWiringTest can prove GraphModel::
    // wireLiveConnection's new Midi branch actually delivers events through
    // a real AudioProcessorGraph::processBlock(), not just that connect()
    // records the topology. A second PianoRollProcessor wouldn't do here -
    // AudioProcessorGraph::isConnectionLegal refuses a Midi connection
    // unless the destination's acceptsMidi() is true (confirmed by reading
    // juce_AudioProcessorGraph.cpp), and PianoRollProcessor's is false (it's
    // a source, not a sink) - so the destination has to be something that
    // actually declares MIDI acceptance, same as buildPluginDescriptor's
    // real plugin-node case.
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
                // MidiSwitch's own wiring test (runMidiSwitchWiringTest)
                // needs to see forced note-offs too, unlike every earlier
                // user of this fixture, which only ever cared about
                // note-ons - additive, doesn't change receivedPitches'
                // existing meaning for any of those.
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

    // Node grouping: minimal AudioPluginInstance fixtures for proving real
    // audio actually crosses a Group's boundary redirect (GraphModel::
    // wireLiveConnection's Group case), not just that the topology looks
    // right — same minimal-override-set precedent as MidiRecordingPlugin
    // above, for audio instead of MIDI. ConstantAudioSource writes a known
    // value to every sample so a captured value downstream is unambiguous;
    // AudioCaptureSink records the last block's first sample per channel.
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

    // AudioCaptureSink's exact analogue, but with a genuine 1-channel
    // (mono) input bus instead of stereo -
    // runMonoAudioInputPortTruncatesWithoutSumsWiderSourcesTest uses this
    // to prove a plain 1-channel audio input port that does NOT set
    // PortDescriptor::sumsWiderSources still only
    // ever carries the source's channel 0 through unchanged (the existing,
    // pre-this-fix truncation behavior every other 1-channel port in the
    // graph - e.g. a hosted plugin's mono main bus or an enabled mono
    // sidechain - must keep). A live 1-channel juce::AudioProcessor bus is
    // needed here, not just a NodeDescriptor with `channels = 1` - JUCE's
    // own AudioProcessorGraph::isConnectionLegal checks the LIVE
    // processor's bus layout too, not just GraphModel's own descriptor-
    // derived channel-range bookkeeping.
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
        const auto edgeId = model.connect (1, 2, 2, 1); // node 1 out -> node 2 in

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

        const auto e1 = model.connect (1, 2, 2, 1); // 1 -> 2
        const auto e2 = model.connect (2, 2, 3, 1); // 2 -> 3
        expect (e1 != invalidEdgeId && e2 != invalidEdgeId, "the two non-cyclic edges should connect normally");

        const auto closing = model.connect (3, 2, 1, 1); // 3 -> 1, would close 1->2->3->1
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

        const auto e1 = model.connect (1, 2, 2, 1); // 1 -> 2
        const auto e2 = model.connect (2, 2, 3, 1); // 2 -> FeedbackDelay.in
        expect (e1 != invalidEdgeId && e2 != invalidEdgeId, "the two non-cyclic edges should connect normally");

        const auto closing = model.connect (3, 2, 1, 1); // FeedbackDelay.out -> 1
        expect (closing != invalidEdgeId,
               "closing the same shape of cycle through a FeedbackDelay node must be accepted");
        expect (model.containsEdge (closing), "the accepted closing edge should be stored");
        expectEquals (model.getAllEdges().size(), (size_t) 3, "all three edges of the loop should now exist");
    }

    // 1 -> 2 -> FD -> 1 is legal, but 2 -> 1 then closes 1 -> 2 -> 1 with no
    // FeedbackDelay on it. The component {1, 2, FD} holds one, which the old
    // "component has a FeedbackDelay" rule took as enough.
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

        // Two illegal loops sharing nodes: 1 -> 2 -> 3 -> 1 and 2 -> 3 -> 2.
        // The last-restored cable of the component goes first (3 -> 2),
        // then that of what is left (3 -> 1). 1 -> 2 -> 3 survives.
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

    // Gain -> Envelope Follower (audio), Follower -> Gain's level (Control):
    // a sidechain on the follower's own source. The Control edge is
    // delivered between passes and never becomes a graph connection, so
    // there is no loop. It used to count as one: the audio cable was refused
    // when wired second, and dropped from the project on every load.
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

    // Resampler node design: one logical node is backed by two real
    // AudioProcessorGraph nodes (ResamplerCaptureProcessor at the ordinary
    // id, ResamplerPlaybackProcessor at its own reserved id) - see
    // GraphModel::addLiveResamplerNode. Verified purely by live node COUNT
    // deltas (same precedent runEdgeLevelTapLifecycleTest already
    // establishes), not by reaching into either private id-mapping method.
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

        // A native Gain node reports no latency of its own, so the two are
        // given one here through juce::AudioProcessor's own public setter.
        // The walk under test reads exactly that number, and a genuinely
        // latent node (a hosted plugin) would be a far heavier fixture than
        // what is purely a graph-traversal question needs.
        if (auto* p = model.getLiveProcessor (1)) p->setLatencySamples (128);
        if (auto* p = model.getLiveProcessor (2)) p->setLatencySamples (64);

        expectEquals (model.getUpstreamAudioLatencySamples (3), 0, "nothing is wired into Audio In yet");

        expect (model.connect (1, 2, 2, 1) != invalidEdgeId, "Gain1.out -> Gain2.in");
        expect (model.connect (2, 2, 3, 1) != invalidEdgeId, "Gain2.out -> Resampler.Audio In");

        expectEquals (model.getUpstreamAudioLatencySamples (2), 128, "one hop upstream reports that hop's own latency");
        expectEquals (model.getUpstreamAudioLatencySamples (3), 192, "two hops sum along the path");

        // Closing the loop back through the Resampler is legal
        // (nodeKindBreaksFeedbackCycle) - the walk must terminate on it
        // rather than accumulate around the cycle forever.
        expect (model.connect (3, 2, 1, 1) != invalidEdgeId, "Resampler.Audio Out -> Gain1.in closes a legal cycle");
        expectEquals (model.getUpstreamAudioLatencySamples (3), 192,
                      "a cycle through the Resampler must not change (or unbound) the figure");
    }

    // Regression test for the gap the oscillator-FM feature's final review
    // caught: the approved design (the removed spec 2026-08-24-oscillator-fm-design (git history)'s "FM-In is mono, stereo wire summed L+R")
    // was documented but never actually implemented - wireLiveConnection's
    // channel-wiring loop used to only ever carry a 2-channel source's
    // channel 0 through to a 1-channel destination, silently dropping
    // channel 1 instead of summing it. FM In (Oscillator's "FM In", port id
    // 3, one channel) is the only port that currently OPTS IN to that
    // summing - PortDescriptor::sumsWiderSources == true, decided in one
    // place by GraphTypes.h's portSumsWiderSources(). It is emphatically
    // NOT the only 1-channel audio input port that can exist: a hosted
    // plugin declaring a mono main bus (or an enabled mono sidechain) gets
    // one too, straight from its own live JUCE bus layout, and must keep
    // truncating - that's exactly what
    // runMonoAudioInputPortTruncatesWithoutSumsWiderSourcesTest just below
    // exists to hold in place.
    //
    // Uses ConstantAudioSource/AudioCaptureSink's own file (this test only
    // needs the source half) and getEdgeLevel's own established pattern
    // (runMeterNodePassthroughTest) for the signal-level half: the level
    // tap sitting on this edge is a byte-identical pass-through
    // (LevelTapProcessor's own class comment), so whatever peak it reports
    // is exactly what reaches the Oscillator's live FM In bus, sample for
    // sample - a clean way to prove the SUM actually lands on the
    // destination without needing to reason about the Oscillator's own FM
    // oversampling/crossfade engine at all.
    void runOscillatorFmInSumsStereoSourceTest()
    {
        GraphModel model;

        NodeDescriptor sourceDesc;
        sourceDesc.id = 1;
        sourceDesc.kind = NodeKind::PluginInstance;
        sourceDesc.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        // Same value on both channels (ConstantAudioSource writes it to
        // every channel it has) - if the fix is working, the tap should
        // read 2x this value (0.3 + 0.3), not 1x (which is what channel-0-
        // only truncation would still produce, since both channels happen
        // to carry the same value here).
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

        // Topology check: both of the source's channels should now be
        // wired out (not just channel 0), both landing on the SAME
        // destination node/channel - the tap's one mono channel.
        // GraphModel::toGraphNodeId(NodeId) is a private identity mapping
        // onto the raw NodeID value (confirmed by reading GraphModel.cpp;
        // the same equivalence is already relied on elsewhere in this file
        // for a manually-added node, e.g. the Group-boundary tests'
        // "groupInputGraphId" comment), so the source's own graph node id
        // is just NodeID{1} here - no private access needed to check this.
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

        // Signal-level check: render real audio and confirm the tap's
        // reported peak reflects both channels summed.
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        // Several blocks so the tap's own peak-hold/RMS ballistics
        // (LevelTapProcessor.h, ~300ms release) have time to settle near
        // the constant source's true summed value, not just a partial rise.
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
        model.getTransportState().setTempo (60.0);   // samplesPerBeat=800, block=200=0.25 beat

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
        // One pulse at beat 0.5625 (block 2's own sample 50) - a
        // deliberately different pitch (1, not 60) to also prove a
        // trigger's own pitch is irrelevant. Lands well after the
        // Sequencer's own step-0 note-on (block 0), while it's still
        // sounding.
        model.setPianoRollPattern (2, { { 1, 0.5625, 0.05, 1.0f } }, 8.0);

        NodeDescriptor receiverDesc;
        receiverDesc.id = 3;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeTrigger = model.connect (2, 1, 1, 2);   // trigger source -> Sequencer's Trigger In
        const auto edgeOut = model.connect (1, 1, 3, 1);       // Sequencer MIDI Out -> receiver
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

        // Block 0 fires the Sequencer's own step-0 note-on; block 2 is
        // where the PianoRoll's own trigger pulse actually lands and must
        // be forwarded through as a real Note On into the Sequencer's live
        // Trigger In port, cutting the still-sounding note and restarting
        // it - proving GraphModel::connect/wireLiveConnection genuinely
        // deliver a MIDI edge into this new port, not just that the
        // descriptor lists it.
        expect (receiver->receivedPitches.size() >= 2,
                "the receiver should see the initial note-on and at least one trigger-restarted note-on");
        expect (! receiver->receivedNoteOffPitches.empty(),
                "the trigger's own cut must forward a real note-off too");
        for (auto p : receiver->receivedPitches)
            expectEquals (p, SequencerProcessor::fixedPitch,
                          "every emitted note must still be fixedPitch, regardless of the trigger source's own pitch (1)");

        graph.releaseResources();
    }

    // The test that specifically proves MidiSwitch's multi-real-node MIDI
    // disambiguation actually works end to end, not just that ports
    // connect: two distinct upstream PianoRoll sources wired to two
    // different MidiSwitch input ports, a plugin receiver wired to its one
    // MIDI Out, run across a grid boundary in Manual mode (a queued switch)
    // — the recorded output must only ever contain one source's notes at a
    // time, and a forced note-off must appear at the switch point for the
    // outgoing source's still-sounding note.
    //
    // Grid = 1 quarter-beat-of-a-bar (setMidiSwitchState(1, 4, ...) below,
    // 1/4 = 0.25 beats), tempo/sample-rate chosen the same way every other MIDI-timing
    // test in this file is (samplesPerBeat = 800 at 800Hz/60bpm) so the
    // grid boundary lands exactly at the end of block 0 (200 samples = 0.25
    // beats).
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
        // Sounding from beat 0, long enough to still be "on" when the
        // switch happens - proves the forced-note-off path.
        model.setPianoRollPattern (1, { { 60, 0.0, 4.0, 1.0f } }, 8.0);

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PianoRoll;
        sourceB.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceB);
        // A distinct pitch (72, not 60) starting right at the grid
        // boundary the switch lands on (beat 0.5, the start of block 2), so
        // its note-on is unambiguous evidence input B is the one now
        // flowing through. A second note at beat 0.25, while A is still
        // active, must never pass: events route by their own sample.
        model.setPianoRollPattern (2, { { 70, 0.25, 0.2, 1.0f }, { 72, 0.5, 4.0, 1.0f } }, 8.0);

        NodeDescriptor midiSwitch;
        midiSwitch.id = 3;
        midiSwitch.kind = NodeKind::MidiSwitch;
        midiSwitch.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (midiSwitch);
        // 1/4 (of a bar) grid, Manual mode - see this test's own comment.
        model.setMidiSwitchState (3, MidiSwitchMode::Manual, 1, 4, {}, {});

        NodeDescriptor receiverDesc;
        receiverDesc.id = 4;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);   // source A -> MidiSwitch In 1
        const auto edgeB = model.connect (2, 1, 3, 2);   // source B -> MidiSwitch In 2
        const auto edgeOut = model.connect (3, 3, 4, 1); // MidiSwitch Out -> receiver
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges (two distinct MIDI sources into two different MidiSwitch inputs, "
               "plus its own MIDI Out into a receiver) should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: [0, 0.25) beats - source A's note-on should reach the
        // receiver; source B hasn't started yet (its note-on is exactly at
        // beat 0.25, the block boundary, so it belongs to block 1).
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);

        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "before any switch, input 1 (source A, pitch 60) should be the one passed through");
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 72)
                == receiver->receivedPitches.end(),
               "source B's pitch 72 must not appear before the switch - only one input is ever active at a time");

        // Queue a manual switch to input 2 - lands on the next grid
        // boundary block 1 crosses: beat 0.5, its very end.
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

    // Melody C# (61) into MIDI In, a D (62) into Key. In C major 61 would
    // snap to 60; with Key D held it is in D major and passes as 61. The
    // Key note itself must never reach MIDI Out.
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
            // From beat 0.25 (block 1), not 0: each new edge's tap sends a
            // CC 123 flush in block 0, which would also clear the Key note.
            model.setPianoRollPattern (id, { { pitch, 0.25, 4.0, 1.0f } }, 8.0);
        };
        addRoll (1, 61);   // melody
        addRoll (2, 62);   // key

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
        // From beat 0.25 (block 1): block 0 carries each new edge's CC 123.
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

    // Reported bug: switching a MidiSwitch's active input while a note was
    // held could leave that note stuck sounding forever if the user then
    // tried to fix it by removing the wire feeding that input - disconnect
    // only ever tore down the edge, it never told MidiSwitchOutputProcessor
    // its active input's source was gone, and the processor's own
    // note-tracking only reacts to the active PORT changing, which a bare
    // disconnect on the still-active port never does. Proves both halves of
    // the fix: disconnecting the ACTIVE input's edge force-releases its
    // sounding note, and disconnecting an INACTIVE input's edge does NOT
    // touch the active input's still-sounding note (no spurious cutoff).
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
        // Long enough (8 beats in an 8-beat loop) to still be "on" for
        // every block this test runs - standing in for a real MIDI
        // keyboard's key genuinely still held down when the wire is pulled.
        model.setPianoRollPattern (1, { { 60, 0.0, 8.0, 1.0f } }, 8.0);

        NodeDescriptor sourceB;
        sourceB.id = 2;
        sourceB.kind = NodeKind::PianoRoll;
        sourceB.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (sourceB);
        // Never active in this test - only here to prove disconnecting it
        // has no effect on input 1's sounding note.

        NodeDescriptor midiSwitch;
        midiSwitch.id = 3;
        midiSwitch.kind = NodeKind::MidiSwitch;
        midiSwitch.ports.push_back ({ 1, "MIDI In 1", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 2, "MIDI In 2", PortKind::Midi, PortDirection::In, 0 });
        midiSwitch.ports.push_back ({ 3, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (midiSwitch);
        model.setMidiSwitchState (3, MidiSwitchMode::Manual, 1, 4, {}, {});   // Manual: input 1 stays active throughout

        NodeDescriptor receiverDesc;
        receiverDesc.id = 4;
        receiverDesc.kind = NodeKind::PluginInstance;
        receiverDesc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
        auto receiverInstance = std::make_unique<MidiRecordingPlugin>();
        auto* receiver = receiverInstance.get();
        model.addPluginNode (receiverDesc, std::move (receiverInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);   // source A -> MidiSwitch In 1 (active)
        const auto edgeB = model.connect (2, 1, 3, 2);   // source B -> MidiSwitch In 2 (inactive)
        const auto edgeOut = model.connect (3, 3, 4, 1); // MidiSwitch Out -> receiver
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: input 1's note-on reaches the receiver, and stays
        // "sounding" as far as MidiSwitchOutputProcessor can tell.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "input 1's note-on should reach the receiver");

        // Disconnecting the INACTIVE input (2) must not force any release -
        // nothing sounding came from it.
        model.disconnect (edgeB);
        receiver->receivedNoteOffPitches.clear();
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (receiver->receivedNoteOffPitches.empty(),
               "disconnecting an inactive input's edge must not force-release the active input's sounding note");

        // Disconnecting the ACTIVE input (1) - its source is now gone and
        // can never send pitch 60's real note-off itself. This is the bug:
        // before the fix, nothing here ever released it.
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

    // Trigger mode pass: proves the dedicated "Trigger In" port
    // (MidiSwitchOutputProcessor::triggerInPortId) is a real, live-wired
    // MIDI destination through GraphModel::connect()/wireLiveConnection —
    // not just that the standalone processor advances when handed events
    // directly (MidiSwitchProcessorTests.cpp's own Trigger tests already
    // cover that offline). Two PianoRoll sources feed MidiSwitch's two
    // numbered inputs, a THIRD PianoRoll feeds its Trigger In with one
    // note (a pure trigger pulse — its own pitch is never passed through,
    // only its Note On timing matters), and a receiver plugin is wired to
    // MidiSwitch's own MIDI Out. A Trigger In Note On only ARMS the next
    // step — the switch itself commits at the next grid boundary, exactly
    // like a manual click-to-queue (GraphTypes.h's MidiSwitchMode comment) —
    // so the trigger pulse fires early in the bar (beat 0.25) while source
    // B's own note is scheduled to start right at the 1-beat grid boundary
    // (beat 1.0) where the arm actually commits, same "the newly-active
    // input's note-on lands in the same block the switch itself happens"
    // shape runMidiSwitchWiringTest already uses.
    void runMidiSwitchTriggerWiringTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (800.0);
        model.getTransportState().setTempo (60.0);   // samplesPerBeat = 800, block = 200 samples = 0.25 beat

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
        // Starts at beat 1.0 - the 1-beat grid boundary where the trigger's
        // arm (below) actually commits, so its own note-on is captured in
        // the exact block the switch to it happens.
        model.setPianoRollPattern (2, { { 72, 1.0, 4.0, 1.0f } }, 8.0);

        NodeDescriptor triggerSource;
        triggerSource.id = 3;
        triggerSource.kind = NodeKind::PianoRoll;
        triggerSource.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (triggerSource);
        // Pitch is irrelevant, only Note On timing matters to a Trigger In
        // port. The pulse at beat 0.25 arms the sequence's step 1 (input 2) -
        // well before the grid boundary at beat 1.0, where it actually commits.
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

        const auto edgeA = model.connect (1, 1, 4, 1);                                     // source A -> In 1
        const auto edgeB = model.connect (2, 1, 4, 2);                                     // source B -> In 2
        const auto edgeTrigger = model.connect (3, 1, 4, MidiSwitchOutputProcessor::triggerInPortId);   // trigger source -> Trigger In
        const auto edgeOut = model.connect (4, 3, 5, 1);                                   // MidiSwitch Out -> receiver
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeTrigger != invalidEdgeId && edgeOut != invalidEdgeId,
               "every edge, including the one into the dedicated Trigger In port, should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 0, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (0, 200);

        // Block 0: [0, 0.25) - source A's note-on passes through; step 0
        // (input 1) is active and no trigger has fired yet.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 60)
                != receiver->receivedPitches.end(),
               "source A's note should pass through before any trigger fires");

        // Block 1: [0.25, 0.5) - the trigger pulse lands here, ARMING step 1
        // (input 2) — well before the 1-beat grid boundary at beat 1.0, so
        // this must NOT switch yet (the reported bug: triggering used to
        // ignore the grid entirely).
        receiver->receivedPitches.clear();
        receiver->receivedNoteOffPitches.clear();
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);

        auto* switchProc = dynamic_cast<MidiSwitchOutputProcessor*> (model.getLiveProcessor (4));
        expect (switchProc != nullptr, "the MidiSwitch node should have a live output processor");
        expectEquals (switchProc->getActiveInput(), (PortId) 1, "arming must not switch before the next grid boundary");

        // Blocks 2-3: [0.5, 1.0) - waiting for the grid boundary.
        for (int b = 0; b < 2; ++b)
        {
            juce::MidiBuffer midi;
            graph.processBlock (buffer, midi);
            model.getTransportState().advance (200);
        }

        // Block 3's own boundary crossing (beat 1.0) committed the armed
        // step, forcing a note-off for input 1's still-sounding pitch 60.
        expectEquals (switchProc->getActiveInput(), (PortId) 2, "the armed step should commit exactly on the next grid boundary");
        expect (std::find (receiver->receivedNoteOffPitches.begin(), receiver->receivedNoteOffPitches.end(), 60)
                != receiver->receivedNoteOffPitches.end(),
               "switching away from input 1 must force a note-off for its still-sounding pitch 60");

        // Block 4: [1.0, 1.25) - source B's own note-on (scheduled at beat
        // 1.0, the exact instant the switch committed) is captured on THIS
        // block, now that input 2 is active.
        { juce::MidiBuffer midi; graph.processBlock (buffer, midi); }
        model.getTransportState().advance (200);
        expect (std::find (receiver->receivedPitches.begin(), receiver->receivedPitches.end(), 72)
                != receiver->receivedPitches.end(),
               "after the trigger commits, input 2 (source B, pitch 72) should now be passed through");

        graph.releaseResources();
    }

    // AudioSwitch's exact analogue of runMidiSwitchWiringTest above, using
    // ConstantAudioSource/AudioCaptureSink (this file's own audio-domain
    // fixtures, already used by e.g. runMeterNodePassthroughTest) instead
    // of MidiRecordingPlugin - proves the live-graph channel-range wiring
    // (GraphModel::audioChannelRangeForPort's own NodeKind::AudioSwitch
    // branch) actually works end to end, not just the offline processor
    // logic AudioSwitchProcessorTests.cpp already covers. AudioCaptureSink
    // only ever records a block's OWN sample 0, so every check here runs
    // several blocks after the switch to guarantee the ~6-sample crossfade
    // (AudioSwitchProcessor::crossfadeSeconds) has long since settled.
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
        // 1/4 (of a bar) grid, Manual mode - same convention
        // runMidiSwitchWiringTest's own comment establishes.
        model.setAudioSwitchState (3, AudioSwitchMode::Manual, 1, 4, {}, {});

        NodeDescriptor sinkDesc;
        sinkDesc.id = 4;
        sinkDesc.kind = NodeKind::PluginInstance;
        sinkDesc.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::In, 2 });
        auto sinkInstance = std::make_unique<AudioCaptureSink>();
        auto* sink = sinkInstance.get();
        model.addPluginNode (sinkDesc, std::move (sinkInstance));

        const auto edgeA = model.connect (1, 1, 3, 1);                                        // source A -> AudioSwitch In 1
        const auto edgeB = model.connect (2, 1, 3, 2);                                        // source B -> AudioSwitch In 2
        const auto edgeOut = model.connect (3, AudioSwitchProcessor::audioOutPortId, 4, 1);   // AudioSwitch Out -> sink
        expect (edgeA != invalidEdgeId && edgeB != invalidEdgeId && edgeOut != invalidEdgeId,
               "all three edges (two distinct audio sources into two different AudioSwitch inputs, "
               "plus its own Audio Out into a sink) should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 800.0, 200);
        graph.prepareToPlay (800.0, 200);

        juce::AudioBuffer<float> buffer (2, 200);
        juce::MidiBuffer midi;

        // Block 0: the very first sound is a hard snap onto input 1
        // (nothing to fade from - see AudioSwitchProcessor::snapRailsTo),
        // so the sink should already read source A's value cleanly.
        graph.processBlock (buffer, midi);
        model.getTransportState().advance (200);
        expect (! sink->lastSamples.empty(), "the sink should have received a block");
        expectWithinAbsoluteError (sink->lastSamples[0], 0.6f, 0.02f,
                                   "before any switch, input 1 (source A) should be the one passed through");
        expect (std::abs (sink->lastSamples[0] - (-0.3f)) > 0.02f,
               "source B's value must not appear before the switch - only one input is ever active at a time");

        // Queue a manual switch to input 2 - lands on the very next grid
        // boundary (a quarter-beat grid, so the very next block).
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

    // The main regression risk of routing every live connection through a
    // per-edge LevelTapProcessor (GraphModel::wireLiveConnection): the tap
    // is a real extra AudioProcessorGraph node keyed by EdgeId, entirely
    // separate from the two endpoint nodes' own NodeIDs, so it needs its own
    // explicit teardown — removeNode()'s pre-existing reliance on
    // graph.removeNode() cascading connection cleanup only covers the
    // *node* being removed, not a third node (the tap) that merely touched
    // it. Correctness of the level math itself is covered directly in
    // NodeProcessorTests.cpp; this only checks the tap node's lifecycle.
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

        const auto edgeId = model.connect (1, 2, 2, 1); // node 1 out -> node 2 in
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

    // NodeKind::Meter's live processor is MeterProcessor as of the design's
    // Phase 2 (NodeKindTraits::createProcessor) - still audio in == audio
    // out, bit for bit (MeterProcessorTests.cpp covers its own analysis in
    // isolation), so this proves the whole chain a real NodeKind::Meter box
    // in the UI depends on still holds: ProjectController::buildDescriptor's
    // ports, NodeKindTraits::createProcessor's mapping at a plain 2ch stereo bus
    // width, and the generic per-edge LevelTapProcessor plumbing feeding the
    // edge-level assertions below (Output still reads this same tap - only
    // Meter's own Level view moved to MeterProcessor's readings instead).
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

        const auto inEdge = model.connect (1, 1, 2, 1);    // source -> Meter.In
        const auto outEdge = model.connect (2, 2, 3, 1);   // Meter.Out -> sink
        expect (inEdge != invalidEdgeId && outEdge != invalidEdgeId, "both edges should connect");

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        juce::AudioBuffer<float> buffer (2, 512);
        juce::MidiBuffer midi;
        // Run several blocks so the level tap's own ballistics (instant
        // peak attack, ~300ms RMS EMA - see LevelTapProcessor.h) have time
        // to settle near the constant source's own value, not just its
        // first-block partial rise.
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

        // A stepped param (e.g. Filter's Mode) must never become a
        // modulation target - continuously modulating a discrete choice is
        // DSP-unstable, see ParamDescriptor::stepped's own comment.
        auto stepped = makeGainNode (3);
        stepped.params[0].stepped = true;
        model.addNode (stepped);
        expect (! model.setControlTarget (3, 1, true).has_value(),
                "a stepped/discrete param must be rejected as a modulation target");
    }

    /**
        Proves ModulationRouter actually delivers a value into a live
        processor's parameter every block, not just that connect()/
        setEdgeAmount() record metadata - same "observe real audio
        behaviour, don't peek at private state" precedent every DSP test in
        NodeProcessorTests.cpp already follows. A fast (6Hz) LFO wired into
        Gain's own param at full depth should sweep a constant-amplitude
        probe signal's peak over a visible range within a few dozen blocks.
    */
    void runModulationRoutingTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);

        // GainProcessor's real dB range, so the sweep is audible on the
        // live processor.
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

        model.setEdgeAmount (edgeId, 1.0f);   // full depth
        model.setParam (1, 1, -12.0f);        // base gain = -12 dB

        auto& graph = model.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, 44100.0, 512);
        graph.prepareToPlay (44100.0, 512);

        auto* gainProcessor = model.getLiveProcessor (1);
        expect (gainProcessor != nullptr, "Gain node should have a live processor");

        juce::AudioBuffer<float> graphBuffer (2, 512);
        juce::MidiBuffer midi;

        float minPeak = 1.0e9f, maxPeak = -1.0e9f;

        // 40 blocks at 512 samples/44.1kHz is ~465ms - nearly 3 full cycles
        // of a 6Hz LFO, plenty of time for Gain's 20ms SmoothedValue ramp
        // to visibly track the modulation rather than merely settle once.
        for (int i = 0; i < 40; ++i)
        {
            graphBuffer.clear();
            graph.processBlock (graphBuffer, midi);      // advances the LFO's own phase/output cell
            model.getModulationRouter().deliverBlock();   // pushes it into Gain's live param

            juce::AudioBuffer<float> probe (2, 64);
            for (int ch = 0; ch < 2; ++ch)
                for (int s = 0; s < 64; ++s)
                    probe.setSample (ch, s, 1.0f);   // constant-amplitude probe signal

            juce::MidiBuffer probeMidi;
            gainProcessor->processBlock (probe, probeMidi);

            const float peak = probe.getMagnitude (0, 0, 64);
            minPeak = juce::jmin (minPeak, peak);
            maxPeak = juce::jmax (maxPeak, peak);
        }

        expect (maxPeak - minPeak > 0.2f,
                "an LFO wired into Gain's param at full depth should sweep its live output over a visible "
                "range across a few dozen blocks");

        // Modulation system bug-fix pass: the same live value deliverBlock()
        // just applied to the real processor should also be readable back
        // via the UI-display-only cell (ModulationRouter::tryGetLiveValue) -
        // proves the wiring in republishModulationRoutes() (route.liveValue)
        // actually reaches the cell ProjectController::pollAllNodeState()'s
        // modulation scan polls, not just that *something* was delivered to the processor.
        const auto liveValue = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveValue.has_value(), "a param with an active route should have a live value to report");
        if (liveValue.has_value())
            expect (*liveValue >= -60.0f && *liveValue <= 12.0f,
                    "the reported live value should be within Gain's own [-60, 12] dB range, same as the live processor's");

        expect (! model.getModulationRouter().tryGetLiveValue (2, 1).has_value(),
                "a param with no route ever built against it should report no live value, not a stale zero");
    }

    // The spec's actual reproduction: an Envelope with 0ms Attack modulating
    // an Oscillator's Coarse Tune. Because router.deliverBlock() runs after
    // graph.processBlock(), the note's own pass renders at the unmodulated
    // Coarse Tune and the modulated value only lands at that pass's tail.
    // Sub-dividing the callback shrinks "that pass" from the whole device
    // buffer to one sub-block. This test measures the transport samples that
    // elapse between the note and the modulated value landing - which is
    // exactly the window during which the Oscillator would render at the
    // stale pitch.
    juce::int64 firstModulatedSampleForSubBlock (int subBlock)
    {
        constexpr double sampleRate = 44100.0;
        constexpr int deviceBuffer = 882;
        constexpr float coarseThreshold = 12.0f;   // half the +-24 semitone range

        GraphModel model;
        model.getTransportState().setSampleRate (sampleRate);
        model.getTransportState().setTempo (60.0);   // 1 beat == 44100 samples

        // PianoRoll drives the Note On from inside the graph, based on the
        // transport position - same approach runLfoRetriggerWiringTest uses
        // to avoid needing an external midiInputNode.
        NodeDescriptor pianoRoll;
        pianoRoll.id = 1;
        pianoRoll.kind = NodeKind::PianoRoll;
        pianoRoll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        model.addNode (pianoRoll);
        model.setPianoRollPattern (1, { { 60, 0.0, 0.5, 1.0f } }, 8.0);   // note starts at beat 0, sample 0

        model.addNode (makeEnvelopeNode (2));
        model.setParam (2, EnvelopeProcessor::attackMsParamId, 0.0f);   // instant-on
        model.setParam (2, EnvelopeProcessor::sustainLevelParamId, 1.0f);   // sits at 1.0 while held

        model.addNode (makeOscillatorNodeWithCoarseTune (3));

        const auto controlPort = model.setControlTarget (3, OscillatorProcessor::coarseTuneParamId, true);
        expect (controlPort.has_value(), "setControlTarget on Coarse Tune should succeed");
        if (! controlPort.has_value())
            return -1;

        const auto modEdge = model.connect (2, EnvelopeProcessor::modOutPortId, 3, controlPort->id);
        expect (modEdge != invalidEdgeId, "the Envelope Mod Out -> Coarse Tune Control edge should connect");
        model.setEdgeUnipolar (modEdge, true);
        model.setEdgeAmount (modEdge, 1.0f);

        juce::ignoreUnused (model.connect (1, 1, 2, 2));   // PianoRoll MIDI Out -> Envelope Retrigger
        juce::ignoreUnused (model.connect (1, 1, 3, 1));   // PianoRoll MIDI Out -> Oscillator MIDI In

        model.setParam (3, OscillatorProcessor::coarseTuneParamId, 0.0f);   // base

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

    /**
        Regression guard for the Signal Field background's per-edge Control
        readout (GraphModel::getEdgeControlValue / ModulationRoute::
        contributionCell). This is deliberately NOT the same thing as the
        edge's own `amount` (a static depth setting the user drags a knob
        to) - the whole reason contributionCell was added rather than just
        reading back the existing edge-amount cell (ModulationRouter::
        getOrCreateEdgeAmountCell) is that the amount cell holds that static
        depth, unmoving even while the source oscillates. Proves the two are
        genuinely different: with a fast LFO wired in at a FIXED full-depth
        amount, getEdgeControlValue must swing over time right along with
        the LFO, exactly like runModulationRoutingTest's own peak-sweep
        proves for the target's live parameter.
    */
    /**
        The bug this proves fixed: before ModulationRouter::deliverBlock knew
        about ParamDescriptor::logarithmic, every Control-rate modulation
        route summed its contribution as a fixed fraction of the target's
        raw linear range (amount * mod * range/2), regardless of where the
        base value currently sat. For a param whose knob sweeps
        logarithmically (a frequency/cutoff, per this codebase's own
        DAW-standard convention - see ParamDescriptor::logarithmic's own
        comment), that fixed-Hz swing is a wildly different FRACTION of the
        knob depending on register - enormous down low, imperceptible up
        high - which is the "modulation changes speed" symptom an LFO
        wired into a Filter's Cutoff actually produces. The fix makes
        deliverBlock() apply a route's depth as a fraction of the
        LOGARITHMIC sweep instead, which has one clean, directly testable
        algebraic consequence: for a logarithmic param whose range starts
        above 0 (so the "floor" is just `min`, no -30dB substitution
        involved), the modulated value is always `base * k` for some k that
        depends only on the route's own depth, never on `base` itself - a
        genuine percentage of wherever the knob currently is, matching what
        was asked for.
    */
    // Macro node: two knobs on ONE node driving two separate targets at two
    // different depths, through the real live graph and the real router.
    // The point is the per-(node, port) source cell: before the Macro node,
    // every source published exactly one value per node, so "two independent
    // outputs from one node" had no coverage anywhere. Also proves knob
    // add/remove keeps the live processor's cells correct, which a
    // descriptor-only test in ProjectControllerTests can't see.
    void runMacroModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        NodeDescriptor macro;
        macro.id = 1;
        macro.kind = NodeKind::Macro;
        // false = sumsWiderSources: irrelevant for a Control port, spelled
        // out explicitly since it now sits between `channels` and
        // controlRangeMin/Max in PortDescriptor's field order.
        macro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                  false, -1.0f, 1.0f });
        macro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (macro);

        // Grow a second knob through the real API, so this also covers
        // addMacroKnob's own live-processor cell wire-up.
        const auto grown = model.addMacroKnob (1);
        expect (grown.has_value(), "growing a second knob should succeed");
        expectEquals ((int) grown->port.id, 2, "the grown knob should take port id 2");

        // Two plain linear targets, identical ranges, so any difference
        // between them can only come from the knobs/depths themselves.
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

        // Both targets sit at base 0; each knob's full-range value therefore
        // shows up directly as the modulated delta.
        model.setParam (2, 1, 0.0f);
        model.setParam (3, 1, 0.0f);

        // Deliberately different knob values, so a bug that collapsed both
        // knobs onto one shared cell (the pre-Macro behaviour) would make
        // the two targets agree and fail the assertion below.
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

        // Swapping the two knobs must swap the two targets, proving the
        // mapping is genuinely per-knob rather than just "some knob moved."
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

        // Removing knob 1 renumbers knob 2 down to 1, which must drop BOTH
        // edges (one pointed at the removed port, one at a port whose id
        // shifted) rather than leaving either silently mis-routed.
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

        // A Cutoff-shaped target (20..20000, matches FilterProcessor::
        // cutoffParamId exactly) and a second, ordinary linear target with
        // the same range - proves the new branch is opt-in and leaves the
        // pre-existing linear behaviour untouched.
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

        // Pin the LFO's own published Control Out value directly rather than
        // running real audio blocks and waiting for its sine to reach a
        // known phase - deliverBlock() only ever reads this cell, so this is
        // the same value a live LFO would eventually publish, just
        // deterministic. A single-sample "block" (constant, so deliverBlock's
        // own change-gate guard takes its cheap single-value path, exactly
        // this test's intent - see SourceValueBlock's own comment for why a
        // genuinely-varying source instead gets full per-sample resolution).
        // Message-thread call, same contract getOrCreateSourceValueCell's
        // own header comment documents.
        auto* lfoCell = model.getModulationRouter().getOrCreateSourceValueCell (3, 1);
        lfoCell->samples[0] = 1.0f;
        lfoCell->numSamples = 1;

        // Two very different base values, both comfortably inside
        // [20, 20000] even after the modulation below is applied.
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

        // The fix's actual invariant: the RATIO of modulated/base is the
        // same regardless of where base sits, for the logarithmic target.
        const float logRatioLow = *logLow / baseLow;
        const float logRatioHigh = *logHigh / baseHigh;
        expect (std::abs (logRatioLow - logRatioHigh) < 0.01f,
                "a logarithmic target's modulated/base ratio should be independent of the base value - "
                "modulation depth is a consistent percentage of the knob, not a fixed linear amount");

        // Contrast: the unmodified linear target's ADDITIVE delta is what
        // stays constant instead - proving the two targets really did take
        // different code paths, not that the ratio assertion above was
        // just accidentally insensitive to the difference.
        const float linDeltaLow = *linLow - baseLow;
        const float linDeltaHigh = *linHigh - baseHigh;
        expect (std::abs (linDeltaLow - linDeltaHigh) < 1.0f,
                "a non-logarithmic target's modulated-minus-base delta should stay constant across different "
                "base values, same as before this fix existed");

        // And the logarithmic target's own raw delta should NOT be constant
        // - this is exactly the bug being fixed (a fixed Hz swing feels huge
        // low in the range and tiny high in it).
        const float logDeltaLow = *logLow - baseLow;
        const float logDeltaHigh = *logHigh - baseHigh;
        expect (std::abs (logDeltaLow - logDeltaHigh) > 100.0f,
                "a logarithmic target's raw delta should differ substantially between a low and a high base - "
                "otherwise this test wouldn't actually be distinguishing the new behaviour from the old");
    }

    /**
        Proves ModulationRouter::deliverBlock() itself (not just a downstream
        node like FilterProcessor) resolves a genuine per-sample curve from a
        source's real per-sample data, rather than a single block-final
        scalar or an interpolation between two block-boundary scalars - see
        ModulationRouter::SourceValueBlock's own comment for why the
        distinction matters (a naive interpolation would flatten a source
        that returns to its starting value by the end of the block, even
        though it swung widely in the middle).

        Uses ModulationRouter directly, with no GraphModel/NodeKind/live
        AudioProcessor involved at all - deliverBlock() only ever reads a
        route's target as a bare ParameterizedNode*, so RecordingParamTarget
        stands in for a live node with zero wiring machinery required.
    */
    void runPerSampleModulationRampTest()
    {
        // Scenario 1: a genuinely-varying source - a half-sine "bump" that
        // starts and ends the block at 0 but peaks at 1.0 in the middle.
        // Any implementation that only looked at (or interpolated between)
        // the block's first/last sample would see a flat, unchanging 0 -
        // only a real per-sample pass-through reproduces the peak.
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

        // Scenario 2: a flat/constant source (numSamples == 1, same shape
        // runLogarithmicModulationTest's own pin uses) - deliverBlock()'s
        // change-gate guard should take the cheap single-value path, this
        // class's original pre-per-sample behaviour, not the ramp path.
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

    // deliverBlock() runs AFTER the source's processBlock, so a route
    // otherwise delivers the block-stale source value. Extrapolation makes it
    // deliver an estimate of the source's NEXT block instead - but only from
    // the second block on (needs one block of history) and only for a source
    // that is genuinely moving within the block.
    void runModulationExtrapolationTest()
    {
        constexpr int numSamples = 32;
        constexpr float slope = 0.001f;   // small, so nothing clips at targetRange { -1, 1 }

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
            snap.routes[0].targetRange = { -1.0f, 1.0f };   // depthScale 0.5 * length 2 == 1, so delivered == predicted
            snap.routes[0].sourceRange = { -1.0f, 1.0f };
            router.publish (std::move (snap));
        };

        auto fillBlock = [&] (float startValue)
        {
            for (int s = 0; s < numSamples; ++s)
                srcCell->samples[(size_t) s] = startValue + slope * (float) s;
            srcCell->numSamples = numSamples;
        };

        // Block 1: linear ramp starting at 0. No history yet -> delivered raw.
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

        // Block 2: same slope, continuing from where block 1 ended.
        target.rampCalls.clear();
        const float block2Start = slope * (float) numSamples;
        fillBlock (block2Start);
        publishRoute();
        router.deliverBlock();
        expect (target.rampCalls.size() == 1, "block 2 resolves per-sample");
        if (target.rampCalls.size() == 1)
        {
            // pred[s] = 2*cur[s] - prev[s] = 2*(block2Start + slope*s) - (slope*s)
            //         = 2*block2Start + slope*s  -> exactly block 3's own first N samples.
            const float expectedFirst = 2.0f * block2Start;
            const float expectedLast = 2.0f * block2Start + slope * (float) (numSamples - 1);
            expectWithinAbsoluteError (target.rampCalls[0][0], expectedFirst, 1e-4f,
                                       "block 2 delivers a one-block-ahead extrapolation (2*cur - prev), leading the source");
            expectWithinAbsoluteError (target.rampCalls[0][(size_t) numSamples - 1], expectedLast, 1e-4f,
                                       "the whole extrapolated block leads by exactly one block");
        }

        // Block 3: a genuinely FLAT block (constant) - extrapolation must NOT
        // fire (linearly extrapolating a hold overshoots); delivered == raw.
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

        // A continuous Gain-shaped target - no Control edge, no
        // mappedControlPort at all: a MIDI mapping targets (nodeId,
        // paramId) directly, bypassing the port/edge layer entirely (see
        // GraphModel::MidiModulationRoute's own comment).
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

        // Bipolar [-1, 1] source value a real MIDI message would publish
        // (see ProjectController::updateMidiMappingSourceValue's own
        // comment) - a full-scale CC value (127/127 -> normalized 1.0 ->
        // bipolar +1.0).
        model.getModulationRouter().getOrCreateMidiHeldValueCell (mappingId)->store (1.0f, std::memory_order_release);
        model.getModulationRouter().deliverBlock();

        const auto live = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (live.has_value(), "a target with an active MIDI route should report a live value");
        if (! live.has_value())
            return;

        // unipolar remaps [-1,1] source to [0,1] -> modLast = 1.0 for a
        // +1.0 source; amount=1.0, unipolar depthScale=1.0 -> full range
        // width (5.0) added on top of base (2.0), clamped to the target's
        // own range - exactly ModulationRouter::deliverBlock()'s existing,
        // completely unchanged formula.
        expectWithinAbsoluteError (*live, 5.0f, 0.01f,
                                   "unipolar amount=1.0 at full-scale MIDI input should push the target to its "
                                   "max, clamped from base(2.0) + 1.0*5.0 = 7.0");

        // Zero-scale MIDI input (CC 0 -> normalized 0.0 -> bipolar -1.0)
        // remaps to modLast = 0.0 under unipolar - no contribution at all.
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
        route.amount = 0.0f;   // inert - isolates this test to the base-cell-refresh behaviour, not the amount math
        model.setMidiModulationRoutes ({ route });

        model.setParam (1, 1, 1.0f);
        model.getModulationRouter().deliverBlock();
        const auto liveAtOne = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveAtOne.has_value() && std::abs (*liveAtOne - 1.0f) < 0.01f,
                "with amount 0, the live value should equal whatever base setParam just set");

        // The regression this test guards: setParam's own base-cell-refresh
        // gate previously only fired for mappedControlPort/Group-mirror
        // cases - a MIDI-mapped target (no mappedControlPort at all) would
        // leave the router's cached base stale the moment the user dragged
        // the knob via the UI, silently diverging from what's displayed.
        model.setParam (1, 1, 4.0f);
        model.getModulationRouter().deliverBlock();
        const auto liveAtFour = model.getModulationRouter().tryGetLiveValue (1, 1);
        expect (liveAtFour.has_value() && std::abs (*liveAtFour - 4.0f) < 0.01f,
                "setParam must refresh the base cell for a MIDI-mapped target even with no mappedControlPort, or "
                "this would read the STALE base (1.0) instead of the new one (4.0)");
    }

    /**
        GraphModel's own edge/descriptor maps are message-thread-only;
        ModulationRouter::deliverBlock() is the audio-thread-only reader
        that must never race a concurrent connect/disconnect/
        setControlTarget/removeNode - see ModulationRouter's class comment
        for the Node::Ptr/stable-cell design this is meant to prove, not
        just reason about. Passing (no crash, no hang, no ASan/TSan
        failure under an instrumented build) is the entire assertion here,
        same "don't mock what could actually race" philosophy
        PluginSandboxTests.cpp already applies to this codebase's other
        cross-thread subsystem.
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

    // Design note 3 (the implementation plan's own name for this): proves
    // GraphModel::wireLiveConnection's Group-redirect case actually
    // delivers real signal end-to-end - external(1) -> Group(2)'s exposed
    // input port -> [redirect] -> GroupInput(3) -> a member Gain(5) ->
    // GroupOutput(4) -> [redirect] -> Group(2)'s exposed output port ->
    // external sink(6). Not just that the metadata/topology looks right.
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
        // Both mirrored boundary ports share id=1 with their respective
        // child's own port below - distinguished by direction, exactly as
        // ProjectController::addGroupPort constructs them.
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

        model.addNode (makeGainNode (5, 0.0f, 0.0f));   // the group's one member
        model.setParam (5, 1, 0.0f);   // 0 dB, unity - GainProcessor's param is dB

        NodeDescriptor sinkDesc;
        sinkDesc.id = 6;
        sinkDesc.kind = NodeKind::PluginInstance;
        sinkDesc.ports.push_back ({ 1, "In", PortKind::Audio, PortDirection::In, 2 });
        auto sinkInstance = std::make_unique<AudioCaptureSink>();
        auto* sink = sinkInstance.get();
        model.addPluginNode (sinkDesc, std::move (sinkInstance));

        const auto e1 = model.connect (1, 1, 2, 1);   // source -> Group.In
        const auto e2 = model.connect (3, 1, 5, 1);   // GroupInput -> member.in
        const auto e3 = model.connect (5, 2, 4, 1);   // member.out -> GroupOutput
        const auto e4 = model.connect (2, 1, 6, 1);   // Group.Out -> sink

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

    // Design note 5's regression test: the Group-boundary redirect isn't a
    // real edge in the metadata graph, but a live cycle through it must
    // still be rejected - every boundary-crossing wire always names the
    // Group node itself as one endpoint, so Tarjan's ordinary metadata-level
    // walk already catches this with zero Group-specific code.
    void runGroupBoundaryCycleRejectedTest()
    {
        GraphModel model;

        NodeDescriptor group;
        group.id = 1;
        group.kind = NodeKind::Group;
        group.ports.push_back ({ 1, "In",  PortKind::Audio, PortDirection::In,  2 });
        group.ports.push_back ({ 1, "Out", PortKind::Audio, PortDirection::Out, 2 });
        model.addNode (group);

        model.addNode (makeGainNode (2, 0, 0));   // an "external" node

        const auto e1 = model.connect (2, 2, 1, 1);   // external.out -> Group.In
        expect (e1 != invalidEdgeId, "the first leg should connect fine");

        const auto e2 = model.connect (1, 1, 2, 1);   // Group.Out -> external.in - closes a 2-cycle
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

        model.addNode (makeGainNode (3, 0, 0));   // never reparented - lives at the root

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

        // Nested exposure: the Group's own mirror can itself be re-exposed
        // to an outer Group one level further up - a free consequence of
        // setParam()'s redirect recursing, not dedicated code, but worth an
        // explicit test rather than an assumption.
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

    // Proves a Group's exposed-param mirror (the "grp" button) can itself
    // become a modulation target, and that a Control edge landing on it
    // actually delivers through to the real source's live value via
    // GraphModel::resolveModulationTarget - not just that the metadata
    // looks right. A Macro knob is the source (real Control-Out cell, no
    // live processor timing quirks to account for), driving a Gain node's
    // exposed param through its parent Group's own mirrored knob.
    void runGroupExposedParamModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        NodeDescriptor macro;
        macro.id = 1;
        macro.kind = NodeKind::Macro;
        // false = sumsWiderSources: irrelevant for a Control port, spelled
        // out explicitly since it now sits between `channels` and
        // controlRangeMin/Max in PortDescriptor's field order.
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

        // The "mod" button on the MIRROR itself (not the source) - mints a
        // Control-In port on the GROUP's own port list, independent of
        // whether the real source ever gets its own separate one.
        const auto mirrorPort = model.setControlTarget (2, mirror->id, true);
        expect (mirrorPort.has_value(), "the mirror's own param should accept a Control port, same as any other");
        expect (model.getNodeDescriptor (3)->params[0].mappedControlPort == std::nullopt,
               "the real source's own param must stay un-mapped - the mirror's port is a separate surface");

        const auto edge = model.connect (1, MacroProcessor::portIdForKnob (1), 2, mirrorPort->id);
        expect (edge != invalidEdgeId, "the Macro's Control Out should connect straight onto the Group's own mirrored port");

        model.setEdgeAmount (edge, 1.0f);
        model.setParam (3, 1, 0.0f);          // base sits at the range's minimum
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 1.0f);   // knob at max

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // The route was built against the Group's edge, but must resolve
        // and deliver into the REAL source node/param's own live-value
        // cell - resolveModulationTarget's whole job. Expected at 0.5, not
        // 1.0: the Macro's bipolar [-1,1] output at full swing (modLast=1)
        // into a linear [0,1] target applies ModulationRouter.cpp's own
        // documented bipolar depthScale=0.5 contract ("full depth sweeps
        // half the knob's travel") - base(0) + amount(1)*modLast(1)*
        // range(1)*0.5 = 0.5 - completely independent of the Group-mirror
        // redirect under test here; a plain, non-Group Macro->Gain edge
        // would land at the exact same 0.5 (see runMacroModulationTest,
        // which never asserts hitting a literal range boundary either).
        const auto live = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (live.has_value(), "the real source should report a live modulated value");
        if (live.has_value())
            expectWithinAbsoluteError (*live, 0.5f, 0.05f,
                                       "a full-swing knob through the mirror's port should drive the real "
                                       "source exactly as far as the same edge would if wired directly onto "
                                       "the source's own Control-In port");

        // Dragging the MIRROR's own knob (not the source directly) must
        // still refresh the base cell republishModulationRoutes resolves
        // this route's base against - that cell lives keyed on the REAL
        // source's (id, paramId), not the mirror's, since the mirror
        // itself has no live processor. setParam's redirect branch used to
        // only refresh a base cell when the DIRECTLY-written param's own
        // mappedControlPort was set, which is never true for a mirror
        // that's exposed-but-not-itself-a-target and never true for the
        // real source either once its OWN mappedControlPort is separate
        // from the mirror's - silently stale base cell otherwise.
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 0.0f);   // knob back to 0 - base alone should show now
        model.setParam (2, mirror->id, 0.5f);                            // drag the MIRROR's own knob, not the source
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        const auto liveAfterMirrorDrag = model.getModulationRouter().tryGetLiveValue (3, 1);
        expect (liveAfterMirrorDrag.has_value(), "the real source should still report a live value after the mirror drag");
        if (liveAfterMirrorDrag.has_value())
            expectWithinAbsoluteError (*liveAfterMirrorDrag, 0.5f, 0.05f,
                                       "dragging the mirror's own knob must refresh the router's base cell for "
                                       "the REAL source, not just the mirror's cosmetic defaultValue - otherwise "
                                       "the modulated value would silently keep summing against a stale base");

        // Un-exposing must clean up the mirror's own port/edge, not just
        // the param entry - otherwise the Group would be left with a
        // dangling Control-In port and/or a still-wired edge pointing at a
        // param that no longer exists.
        const auto removed = model.setGroupParamExposed (3, 1, false);
        expect (removed.has_value(), "un-exposing should still succeed with the mirror itself mapped");
        expect (! model.containsEdge (edge), "un-exposing should drop the edge wired into the mirror's own port");
        expect (model.getNodeDescriptor (2)->ports.empty(),
               "un-exposing should remove the mirror's own Control-In port from the Group too");

        model.getAudioProcessorGraph().releaseResources();
    }

    // Proves a Control-kind boundary port on GroupInput/GroupOutput (the
    // "Control" option in GroupIONode.tsx's Add Port picker) actually
    // routes modulation across the group boundary, both directions in one
    // graph: an external Macro modulates a member's param INSIDE the
    // group (crossing in through a Group.In Control port), and a second
    // internal Macro modulates an external Gain node's param OUTSIDE the
    // group (crossing out through a Group.Out Control port) - proving
    // resolveModulationTarget and resolveModulationSource both actually
    // deliver, not just resolve metadata.
    void runGroupBoundaryModulationTest()
    {
        GraphModel model;
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);

        // External Macro (id 1) -> Group.In Control port -> GroupInput ->
        // member Gain (id 5)'s Control-In.
        NodeDescriptor outerMacro;
        outerMacro.id = 1;
        outerMacro.kind = NodeKind::Macro;
        // false = sumsWiderSources: irrelevant for a Control port, spelled
        // out explicitly since it now sits between `channels` and
        // controlRangeMin/Max in PortDescriptor's field order.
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

        // Internal Macro (id 6) -> GroupOutput -> Group.Out Control port ->
        // external Gain (id 7)'s Control-In.
        NodeDescriptor innerMacro;
        innerMacro.id = 6;
        innerMacro.kind = NodeKind::Macro;
        // false = sumsWiderSources: irrelevant for a Control port, spelled
        // out explicitly since it now sits between `channels` and
        // controlRangeMin/Max in PortDescriptor's field order.
        innerMacro.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                                       false, -1.0f, 1.0f });
        innerMacro.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        model.addNode (innerMacro);
        model.setNodeParentGroup (6, 2);

        model.addNode (makeGainNodeWithParam (7, { 0.0f, 1.0f }, false));   // external, root scope
        const auto externalPort = model.setControlTarget (7, 1, true);
        expect (externalPort.has_value(), "the external target's param should accept a Control port");

        const auto crossingIn = model.connect (1, MacroProcessor::portIdForKnob (1), 2, 1);   // outer Macro -> Group.In
        const auto innerLeg = model.connect (3, 1, 5, memberPort->id);                         // GroupInput -> member
        const auto innerToOut = model.connect (6, MacroProcessor::portIdForKnob (1), 4, 1);    // inner Macro -> GroupOutput
        const auto crossingOut = model.connect (2, 1, 7, externalPort->id);                    // Group.Out -> external

        expect (crossingIn != invalidEdgeId && innerLeg != invalidEdgeId
                    && innerToOut != invalidEdgeId && crossingOut != invalidEdgeId,
               "every boundary-crossing and internal Control edge should connect - the same findPort()/"
               "portKindsCompatible check every other port kind already goes through, no Group- or "
               "Control-specific validation needed in connect()");

        model.setEdgeAmount (crossingIn, 1.0f);
        model.setEdgeAmount (crossingOut, 1.0f);
        model.setParam (5, 1, 0.0f);
        model.setParam (7, 1, 0.0f);
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 1.0f);   // outer knob at max
        model.setParam (6, MacroProcessor::paramIdForKnob (1), 1.0f);   // inner knob at max

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // Expected at 0.5, not 1.0 - a bipolar Macro at full swing into a
        // linear [0,1] target applies ModulationRouter.cpp's own
        // documented depthScale=0.5 bipolar contract, same as
        // runGroupExposedParamModulationTest's own identical note above;
        // nothing about crossing a Group boundary changes that math.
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

        // A boundary port with nothing wired on its OTHER side is a dead
        // end, not a crash: disconnecting the inner leg (GroupInput ->
        // member) must not throw/assert even though the still-live
        // crossingIn edge now names a Group.In port nothing inside the
        // group consumes any more - resolveModulationTarget returns
        // nullopt for it, so republishModulationRoutes silently drops that
        // edge's route rather than resolving to a dangling/incorrect
        // target. A live-value cell, once created, is never pruned (see
        // ModulationRouter's own class comment) so it isn't a usable probe
        // for "is the route still active" here; disconnect()'s own return
        // to a graph state with one fewer edge, processed without incident,
        // is the actual guarantee under test.
        model.disconnect (innerLeg);
        expect (! model.containsEdge (innerLeg), "the inner leg should be gone after disconnect");
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();   // must not assert/crash resolving the now-dangling crossingIn edge

        model.getAudioProcessorGraph().releaseResources();
    }

};

static GraphModelTests graphModelTests;

} // namespace loom
