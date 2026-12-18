#include "GraphModel.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../App/ProjectController.h"
#include "../Nodes/MacroProcessor.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    // Stubs showing tunnels add no delay.
    class TunnelTestAudioSource final : public juce::AudioPluginInstance
    {
    public:
        explicit TunnelTestAudioSource (float v)
            : juce::AudioPluginInstance (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())), value (v) {}

        const juce::String getName() const override { return "TunnelTestAudioSource"; }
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

    class TunnelTestAudioSink final : public juce::AudioPluginInstance
    {
    public:
        TunnelTestAudioSink()
            : juce::AudioPluginInstance (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())) {}

        const juce::String getName() const override { return "TunnelTestAudioSink"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        double getTailLengthSeconds() const override { return 0.0; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            left = buffer.getNumChannels() > 0 ? buffer.getSample (0, 0) : 0.0f;
            right = buffer.getNumChannels() > 1 ? buffer.getSample (1, 0) : 0.0f;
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

        float left = 0.0f, right = 0.0f;
    };

    // Sends a pitch 64 note-on every block.
    class TunnelTestMidiSource final : public juce::AudioPluginInstance
    {
    public:
        TunnelTestMidiSource() : juce::AudioPluginInstance (BusesProperties()) {}

        const juce::String getName() const override { return "TunnelTestMidiSource"; }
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
            midi.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100), 0);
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
    };

    class TunnelTestMidiSink final : public juce::AudioPluginInstance
    {
    public:
        TunnelTestMidiSink() : juce::AudioPluginInstance (BusesProperties()) {}

        const juce::String getName() const override { return "TunnelTestMidiSink"; }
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
                if (metadata.getMessage().isNoteOn())
                    pitches.push_back (metadata.getMessage().getNoteNumber());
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

        std::vector<int> pitches;
    };

    NodeDescriptor makePluginShell (NodeId id, std::vector<PortDescriptor> ports)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::PluginInstance;
        d.ports = std::move (ports);
        return d;
    }

    NodeDescriptor makeTunnel (NodeId id, NodeKind kind, const juce::String& channel, PortKind portKind)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = kind;
        d.tunnelChannel = channel;
        d.ports.push_back (tunnelPortDescriptor (kind, portKind));
        return d;
    }

    NodeDescriptor makeGain (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Gain;
        d.ports.push_back ({ 1, "Audio In", PortKind::Audio, PortDirection::In, 2 });
        d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
        d.params.push_back ({ 1, "Gain", 0.0f, { 0.0f, 1.0f }, true });
        return d;
    }

    NodeDescriptor makeMacro (NodeId id)
    {
        NodeDescriptor d;
        d.id = id;
        d.kind = NodeKind::Macro;
        d.ports.push_back ({ MacroProcessor::portIdForKnob (1), "Macro 1", PortKind::Control, PortDirection::Out, 0,
                              false, -1.0f, 1.0f });
        d.params.push_back ({ MacroProcessor::paramIdForKnob (1), "Macro 1", 0.0f, { -1.0f, 1.0f }, true });
        return d;
    }

    bool hasConnection (const juce::AudioProcessorGraph& graph, NodeId from, NodeId to)
    {
        for (const auto& c : graph.getConnections())
            if (c.source.nodeID.uid == (juce::uint32) from && c.destination.nodeID.uid == (juce::uint32) to)
                return true;
        return false;
    }

    juce::String channelOf (const ProjectController& controller, NodeId id)
    {
        const auto* desc = controller.getGraphModel().getNodeDescriptor (id);
        return desc != nullptr ? desc->tunnelChannel : juce::String ("<missing>");
    }

    std::optional<PortKind> kindOf (const ProjectController& controller, NodeId id)
    {
        const auto* desc = controller.getGraphModel().getNodeDescriptor (id);
        if (desc == nullptr || desc->ports.empty())
            return std::nullopt;
        return desc->ports.front().kind;
    }
}

class TunnelTests final : public juce::UnitTest
{
public:
    TunnelTests() : juce::UnitTest ("Tunnel", "Loom") {}

    void runTest() override
    {
        beginTest ("Audio crosses a tunnel in the same block, and two Tunnel Ins on one channel sum");
        runAudioTest();

        beginTest ("A Control tunnel modulates its target, and fan-in adds");
        runControlTest();

        beginTest ("A cable or a channel move that closes a cycle through a tunnel is refused");
        runCycleTest();

        beginTest ("Removing or retyping a tunnel drops its hidden link and its cables");
        runRemoveAndRetypeTest();

        beginTest ("A tunnel's channel and kind survive save and load, link included");
        runPersistenceTest();

        beginTest ("The freeze set follows only real tunnel links");
        runFreezeSetTest();
    }

private:
    void prepare (GraphModel& model)
    {
        model.getTransportState().setSampleRate (44100.0);
        model.getAudioProcessorGraph().setPlayConfigDetails (0, 2, 44100.0, 64);
        model.getAudioProcessorGraph().prepareToPlay (44100.0, 64);
    }

    void runFreezeSetTest()
    {
        GraphModel model;
        prepare (model);

        const auto audioPort = tunnelPortIdForKind (PortKind::Audio);
        const auto controlPort = tunnelPortIdForKind (PortKind::Control);
        const auto contains = [] (const std::vector<NodeId>& set, NodeId id)
        { return std::find (set.begin(), set.end(), id) != set.end(); };

        model.addNode (makeGain (1));
        model.addNode (makeTunnel (2, NodeKind::TunnelIn, "A", PortKind::Audio));
        model.addNode (makeTunnel (3, NodeKind::TunnelOut, "A", PortKind::Audio));
        model.addNode (makeGain (4));
        model.addNode (makeMacro (5));
        model.addNode (makeTunnel (6, NodeKind::TunnelIn, "A", PortKind::Control));
        expect (model.connect (1, 2, 2, audioPort) != invalidEdgeId);
        expect (model.connect (3, audioPort, 4, 1) != invalidEdgeId);
        expect (model.connect (5, MacroProcessor::portIdForKnob (1), 6, controlPort) != invalidEdgeId);

        const auto set = model.computeFreezeSet (4);
        expect (contains (set, 1) && contains (set, 2) && contains (set, 3), "the linked audio path is frozen");
        expect (! contains (set, 5) && ! contains (set, 6), "a Control tunnel on the same name is not linked");

        model.addNode (makeGain (7));
        model.addNode (makeTunnel (8, NodeKind::TunnelIn, {}, PortKind::Audio));
        model.addNode (makeTunnel (9, NodeKind::TunnelOut, {}, PortKind::Audio));
        model.addNode (makeGain (10));
        expect (model.connect (7, 2, 8, audioPort) != invalidEdgeId);
        expect (model.connect (9, audioPort, 10, 1) != invalidEdgeId);

        const auto blank = model.computeFreezeSet (10);
        expect (! contains (blank, 7) && ! contains (blank, 8), "blank channels never link");
    }

    void runAudioTest()
    {
        GraphModel model;
        prepare (model);

        const PortDescriptor audioOut { 1, "Out", PortKind::Audio, PortDirection::Out, 2 };
        const PortDescriptor audioIn { 1, "In", PortKind::Audio, PortDirection::In, 2 };

        model.addPluginNode (makePluginShell (1, { audioOut }), std::make_unique<TunnelTestAudioSource> (0.25f));
        model.addNode (makeTunnel (2, NodeKind::TunnelIn, "A", PortKind::Audio));
        model.addNode (makeTunnel (3, NodeKind::TunnelOut, "A", PortKind::Audio));
        auto sink = std::make_unique<TunnelTestAudioSink>();
        auto* sinkPtr = sink.get();
        model.addPluginNode (makePluginShell (4, { audioIn }), std::move (sink));

        expect (model.connect (1, 1, 2, 1) != invalidEdgeId, "source -> Tunnel In should connect");
        expect (model.connect (3, 1, 4, 1) != invalidEdgeId, "Tunnel Out -> sink should connect");
        expect (hasConnection (model.getAudioProcessorGraph(), 2, 3), "the tunnel pair should have a hidden graph link");

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);

        expectWithinAbsoluteError (sinkPtr->left, 0.25f, 1.0e-6f, "left should arrive in the very first block");
        expectWithinAbsoluteError (sinkPtr->right, 0.25f, 1.0e-6f, "right should arrive in the very first block");

        // A second Tunnel In on the channel sums.
        model.addPluginNode (makePluginShell (5, { audioOut }), std::make_unique<TunnelTestAudioSource> (0.5f));
        model.addNode (makeTunnel (6, NodeKind::TunnelIn, "A", PortKind::Audio));
        expect (model.connect (5, 1, 6, 1) != invalidEdgeId);

        model.getAudioProcessorGraph().processBlock (buffer, midi);
        expectWithinAbsoluteError (sinkPtr->left, 0.75f, 1.0e-6f, "two Tunnel Ins on one channel should sum");

        // A Tunnel Out on another channel hears nothing.
        auto otherSink = std::make_unique<TunnelTestAudioSink>();
        auto* otherPtr = otherSink.get();
        model.addNode (makeTunnel (7, NodeKind::TunnelOut, "B", PortKind::Audio));
        model.addPluginNode (makePluginShell (8, { audioIn }), std::move (otherSink));
        expect (model.connect (7, 1, 8, 1) != invalidEdgeId);

        model.getAudioProcessorGraph().processBlock (buffer, midi);
        expectWithinAbsoluteError (otherPtr->left, 0.0f, 1.0e-6f, "another channel's Out must stay silent");

        model.getAudioProcessorGraph().releaseResources();
    }

    void runControlTest()
    {
        GraphModel model;
        prepare (model);

        const auto controlPort = tunnelPortIdForKind (PortKind::Control);
        model.addNode (makeMacro (1));
        model.addNode (makeTunnel (2, NodeKind::TunnelIn, "Mod", PortKind::Control));
        model.addNode (makeTunnel (3, NodeKind::TunnelOut, "Mod", PortKind::Control));
        model.addNode (makeGain (4));
        const auto target = model.setControlTarget (4, 1, true);
        expect (target.has_value());
        if (! target.has_value())
            return;

        expect (model.connect (1, MacroProcessor::portIdForKnob (1), 2, controlPort) != invalidEdgeId);
        const auto outEdge = model.connect (3, controlPort, 4, target->id);
        expect (outEdge != invalidEdgeId);
        expect (! hasConnection (model.getAudioProcessorGraph(), 2, 3),
                "a Control tunnel must never become a graph connection");

        model.setEdgeAmount (outEdge, 1.0f);
        model.setParam (4, 1, 0.0f);
        model.setParam (1, MacroProcessor::paramIdForKnob (1), 0.4f);

        juce::AudioBuffer<float> buffer (2, 64);
        juce::MidiBuffer midi;
        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        // depthScale 0.5: knob 0.4 lands at 0.2.
        auto live = model.getModulationRouter().tryGetLiveValue (4, 1);
        expect (live.has_value(), "the target should report a live value");
        if (live.has_value())
            expectWithinAbsoluteError (*live, 0.2f, 0.02f, "the Macro should reach the target through the tunnel");

        // A second Macro on the channel adds.
        model.addNode (makeMacro (5));
        model.addNode (makeTunnel (6, NodeKind::TunnelIn, "Mod", PortKind::Control));
        expect (model.connect (5, MacroProcessor::portIdForKnob (1), 6, controlPort) != invalidEdgeId);
        model.setParam (5, MacroProcessor::paramIdForKnob (1), 0.4f);

        model.getAudioProcessorGraph().processBlock (buffer, midi);
        model.getModulationRouter().deliverBlock();

        live = model.getModulationRouter().tryGetLiveValue (4, 1);
        if (live.has_value())
            expectWithinAbsoluteError (*live, 0.4f, 0.02f, "two sources on one Control channel should add");

        model.getAudioProcessorGraph().releaseResources();
    }

    void runCycleTest()
    {
        GraphModel model;

        model.addNode (makeGain (1));
        model.addNode (makeTunnel (2, NodeKind::TunnelIn, "A", PortKind::Audio));
        model.addNode (makeTunnel (3, NodeKind::TunnelOut, "A", PortKind::Audio));
        model.addNode (makeGain (4));

        expect (model.connect (1, 2, 2, 1) != invalidEdgeId);
        expect (model.connect (3, 1, 4, 1) != invalidEdgeId);
        expect (model.connect (4, 2, 1, 1) == invalidEdgeId,
                "Gain 4 -> Gain 1 closes a loop through the tunnel and must be refused");

        // Legal until channel C becomes B, closing a loop.
        model.addNode (makeTunnel (5, NodeKind::TunnelIn, "B", PortKind::Audio));
        model.addNode (makeTunnel (6, NodeKind::TunnelOut, "C", PortKind::Audio));
        expect (model.connect (4, 2, 5, 1) != invalidEdgeId);
        expect (model.connect (6, 1, 1, 1) != invalidEdgeId);

        expect (model.tunnelChannelWouldCreateCycle (6, "B"), "the move should be reported as a cycle");
        expect (! model.setTunnel (6, "B", PortKind::Audio), "the move must be refused");
        expectEquals (model.getNodeDescriptor (6)->tunnelChannel, juce::String ("C"), "a refused move changes nothing");
        expect (! hasConnection (model.getAudioProcessorGraph(), 5, 6), "and wires no link");
        expect (! model.tunnelChannelWouldCreateCycle (2, "Z"), "moving to an unused channel is never a cycle");

        // A retype drops cables, so it can't loop.
        expect (model.setTunnel (6, "B", PortKind::Control), "a retyping move cannot close a cycle");
    }

    void runRemoveAndRetypeTest()
    {
        GraphModel model;

        model.addNode (makeGain (1));
        model.addNode (makeTunnel (2, NodeKind::TunnelIn, "A", PortKind::Audio));
        model.addNode (makeTunnel (3, NodeKind::TunnelOut, "A", PortKind::Audio));
        model.addNode (makeTunnel (4, NodeKind::TunnelOut, "A", PortKind::Audio));
        const auto feed = model.connect (1, 2, 2, 1);
        expect (feed != invalidEdgeId);

        expect (hasConnection (model.getAudioProcessorGraph(), 2, 3));
        expect (hasConnection (model.getAudioProcessorGraph(), 2, 4), "one In feeds every Out of its channel");

        model.removeNode (3);
        expect (! hasConnection (model.getAudioProcessorGraph(), 2, 3));
        expect (hasConnection (model.getAudioProcessorGraph(), 2, 4), "the other Out keeps its link");

        expect (model.setTunnel (2, "A", PortKind::Midi));
        expect (! model.containsEdge (feed), "retyping drops the audio cable on the old port");
        expectEquals ((int) model.getNodeDescriptor (2)->ports.front().id, (int) tunnelPortIdForKind (PortKind::Midi));
        expect (! hasConnection (model.getAudioProcessorGraph(), 2, 4), "an In and an Out of different kinds never link");

        expect (model.setTunnel (4, "A", PortKind::Midi));
        expect (hasConnection (model.getAudioProcessorGraph(), 2, 4), "same kind again: linked through MIDI");
    }

    void runPersistenceTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory)
                              .getNonexistentChildFile ("loom-tunnel-test", ".loomproj");

        NodeId in = invalidNodeId, out = invalidNodeId;
        {
            ProjectController saver;
            in = saver.addNode (NodeKind::TunnelIn, {});
            out = saver.addNode (NodeKind::TunnelOut, {});
            expect (saver.setTunnelKind (in, PortKind::Midi));
            expect (saver.renameTunnelChannel (in, "Keys"));
            expect (saver.saveProjectToFile (file));
        }

        ProjectController loader;
        expect (loader.loadProjectFromFile (file, sampleRate, blockSize));
        expectEquals (channelOf (loader, in), juce::String ("Keys"));
        expectEquals (channelOf (loader, out), juce::String ("Keys"));
        expect (kindOf (loader, in) == PortKind::Midi);
        expect (kindOf (loader, out) == PortKind::Midi);
        expect (hasConnection (loader.getAudioProcessorGraph(), in, out), "the link is rebuilt on load");

        file.deleteFile();
    }
};

static TunnelTests tunnelTests;

} // namespace loom
