#include "MidiSplitterProcessor.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "NodeKindTraits.h"

#include "../App/ProjectController.h"
#include "../Persistence/ProjectState.h"

#include <juce_core/juce_core.h>

#include <vector>

namespace loom
{

namespace
{
    using P = MidiSplitterProcessor;

    // One block through a bare processor; returns each output's messages.
    struct Harness
    {
        P splitter;

        explicit Harness (int outputs = 2)
        {
            splitter.prepareToPlay (48000.0, 64);
            splitter.setOutputCount (outputs);
        }

        std::vector<std::vector<juce::MidiMessage>> run (const std::vector<juce::MidiMessage>& in)
        {
            juce::AudioBuffer<float> buffer (0, 64);
            juce::MidiBuffer midi;
            int pos = 0;
            for (const auto& m : in)
                midi.addEvent (m, pos++);

            splitter.processBlock (buffer, midi);

            std::vector<std::vector<juce::MidiMessage>> out ((size_t) P::maxOutputs);
            const auto shared = splitter.getOutputs();
            for (int i = 0; i < P::maxOutputs; ++i)
                for (const auto meta : shared->buffers[(size_t) i])
                    out[(size_t) i].push_back (meta.getMessage());

            // The main node never emits on its own pin.
            if (! midi.isEmpty())
                out.clear();
            return out;
        }

        void set (uint32_t id, float v) { splitter.setParamValue (id, v); }
    };

    bool hasNoteOn (const std::vector<juce::MidiMessage>& msgs, int pitch)
    {
        for (const auto& m : msgs)
            if (m.isNoteOn() && m.getNoteNumber() == pitch)
                return true;
        return false;
    }

    bool hasNoteOff (const std::vector<juce::MidiMessage>& msgs, int pitch)
    {
        for (const auto& m : msgs)
            if (m.isNoteOff() && m.getNoteNumber() == pitch)
                return true;
        return false;
    }

    const ParamDescriptor* findParam (const NodeDescriptor& d, uint32_t id)
    {
        for (const auto& p : d.params)
            if (p.id == id)
                return &p;
        return nullptr;
    }

    int outputPortCount (const NodeDescriptor& d)
    {
        int n = 0;
        for (const auto& p : d.ports)
            if (P::isOutputPort (p))
                ++n;
        return n;
    }
} // namespace

class MidiSplitterProcessorTests final : public juce::UnitTest
{
public:
    MidiSplitterProcessorTests() : juce::UnitTest ("MidiSplitterProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("Key mode: notes below the split go to Out 1, at or above it to Out 2; the main pin stays silent");
        runKeySplitTest();

        beginTest ("Key mode with 3 outputs and crossed splits still routes every note to exactly one output");
        runKeyThreeWayTest();

        beginTest ("Velocity mode splits on Note On velocity; the Note Off follows its Note On, not its own velocity");
        runVelocitySplitTest();

        beginTest ("a Note Off follows its Note On even after the split moved mid-note");
        runNoteOffFollowsOwnerTest();

        beginTest ("Channel mode: exact channel matches win, Rest catches the rest, duplicates layer, CC routes by channel");
        runChannelModeTest();

        beginTest ("Round Robin cycles Note Ons across outputs, each Note Off follows its own note");
        runRoundRobinTest();

        beginTest ("non-note messages go to every output outside Channel mode; SysEx always does; poly aftertouch follows its note");
        runBroadcastTest();

        beginTest ("shrinking the output count forgets owners, so stale Note Offs broadcast instead of hitting a renumbered output");
        runShrinkForgetsOwnersTest();

        beginTest ("an output node copies its buffer once per routed pass and emits nothing when the splitter did not run");
        runOutputSerialGuardTest();

        beginTest ("addNode builds MIDI In plus two outputs with Mode and per-output params, and round-trips through the project XML");
        runDescriptorTest();

        beginTest ("add/remove output: ids stay dense, params shift with their output, hidden nodes follow, edges re-point, and undo restores");
        runAddRemoveOutputTest();
    }

private:
    void runKeySplitTest()
    {
        Harness h;
        h.set (P::keyParamBase + 2, 60.0f);

        const auto out = h.run ({ juce::MidiMessage::noteOn (1, 59, (juce::uint8) 100),
                                  juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100) });
        expect (! out.empty(), "the main node's own MIDI pin must be cleared");
        expect (hasNoteOn (out[0], 59) && ! hasNoteOn (out[0], 60), "59 goes to Out 1 only");
        expect (hasNoteOn (out[1], 60) && ! hasNoteOn (out[1], 59), "60 (the split itself) goes to Out 2 only");
        for (int i = 2; i < P::maxOutputs; ++i)
            expect (out[(size_t) i].empty(), "undeclared outputs stay empty");
    }

    void runKeyThreeWayTest()
    {
        Harness h (3);
        h.set (P::keyParamBase + 2, 72.0f);
        h.set (P::keyParamBase + 3, 48.0f);   // crossed: below Out 2's split

        const auto out = h.run ({ juce::MidiMessage::noteOn (1, 40, (juce::uint8) 100),
                                  juce::MidiMessage::noteOn (1, 50, (juce::uint8) 100),
                                  juce::MidiMessage::noteOn (1, 80, (juce::uint8) 100) });

        int total = 0;
        for (const auto& o : out)
            total += (int) o.size();
        expectEquals (total, 3, "each note reaches exactly one output");
        expect (hasNoteOn (out[0], 40), "40 is below every split: Out 1");
        expect (hasNoteOn (out[2], 50), "50 clears Out 3's split (48) only, the last match wins: Out 3");
        expect (hasNoteOn (out[2], 80), "80 clears both, the last output wins: Out 3");
    }

    void runVelocitySplitTest()
    {
        Harness h;
        h.set (P::modeParamId, (float) P::Mode::Velocity);
        h.set (P::velocityParamBase + 2, 64.0f);

        auto out = h.run ({ juce::MidiMessage::noteOn (1, 60, (juce::uint8) 30),
                            juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100) });
        expect (hasNoteOn (out[0], 60) && hasNoteOn (out[1], 62), "soft to Out 1, hard to Out 2");

        // Release velocity 127 would land on Out 2 if split again.
        out = h.run ({ juce::MidiMessage::noteOff (1, 60, (juce::uint8) 127) });
        expect (hasNoteOff (out[0], 60) && ! hasNoteOff (out[1], 60), "Note Off follows the soft note to Out 1");
    }

    void runNoteOffFollowsOwnerTest()
    {
        Harness h;
        h.set (P::keyParamBase + 2, 60.0f);
        auto out = h.run ({ juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100) });
        expect (hasNoteOn (out[1], 64), "64 starts on Out 2");

        h.set (P::keyParamBase + 2, 70.0f);   // 64 now belongs to Out 1's range
        out = h.run ({ juce::MidiMessage::noteOff (1, 64) });
        expect (hasNoteOff (out[1], 64) && ! hasNoteOff (out[0], 64), "its Note Off still goes to Out 2");

        // A velocity-0 Note On is a Note Off too, and a stray one broadcasts.
        out = h.run ({ juce::MidiMessage::noteOn (1, 30, (juce::uint8) 0) });
        expect (hasNoteOff (out[0], 30) && hasNoteOff (out[1], 30), "an unowned Note Off reaches every output");
    }

    void runChannelModeTest()
    {
        Harness h (3);
        h.set (P::modeParamId, (float) P::Mode::Channel);
        h.set (P::channelParamBase + 1, 1.0f);
        h.set (P::channelParamBase + 2, (float) P::restChannel);
        h.set (P::channelParamBase + 3, 1.0f);

        const auto out = h.run ({ juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100),
                                  juce::MidiMessage::noteOn (5, 61, (juce::uint8) 100),
                                  juce::MidiMessage::controllerEvent (5, 64, 127) });

        expect (hasNoteOn (out[0], 60) && hasNoteOn (out[2], 60), "channel 1 layers onto both outputs naming it");
        expect (! hasNoteOn (out[1], 60), "Rest gets nothing a named output took");
        expect (hasNoteOn (out[1], 61) && ! hasNoteOn (out[0], 61) && ! hasNoteOn (out[2], 61),
                "channel 5 matches no output, so only Rest gets it");

        const auto hasCc = [] (const std::vector<juce::MidiMessage>& msgs)
        {
            for (const auto& m : msgs)
                if (m.isController())
                    return true;
            return false;
        };
        expect (hasCc (out[1]) && ! hasCc (out[0]) && ! hasCc (out[2]), "a channel 5 CC routes like a channel 5 note");

        // Without a Rest output, an unmatched channel is filtered out, and an
        // unowned Note Off stays on its channel's outputs.
        h.set (P::channelParamBase + 2, 2.0f);
        auto more = h.run ({ juce::MidiMessage::noteOn (7, 50, (juce::uint8) 100),
                             juce::MidiMessage::noteOff (1, 40) });
        for (int i = 0; i < 3; ++i)
            expect (! hasNoteOn (more[(size_t) i], 50), "channel 7 matches nothing and there is no Rest");
        expect (hasNoteOff (more[0], 40) && hasNoteOff (more[2], 40) && ! hasNoteOff (more[1], 40),
                "an unowned channel 1 Note Off reaches only the channel 1 outputs");
    }

    void runRoundRobinTest()
    {
        Harness h (3);
        h.set (P::modeParamId, (float) P::Mode::RoundRobin);

        auto out = h.run ({ juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100),
                            juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100),
                            juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100),
                            juce::MidiMessage::noteOn (1, 65, (juce::uint8) 100) });
        expect (hasNoteOn (out[0], 60) && hasNoteOn (out[1], 62) && hasNoteOn (out[2], 64), "one note per output in order");
        expect (hasNoteOn (out[0], 65), "the fourth wraps back to Out 1");

        out = h.run ({ juce::MidiMessage::noteOff (1, 62), juce::MidiMessage::noteOff (1, 65) });
        expect (hasNoteOff (out[1], 62) && ! hasNoteOff (out[0], 62) && ! hasNoteOff (out[2], 62), "62's Off goes to Out 2 only");
        expect (hasNoteOff (out[0], 65) && ! hasNoteOff (out[1], 65), "65's Off goes to Out 1 only");

        // 60 is still held on Out 1; playing it again must not take a
        // second voice, or its one Note Off would release two.
        out = h.run ({ juce::MidiMessage::noteOn (1, 60, (juce::uint8) 90),
                       juce::MidiMessage::noteOn (1, 67, (juce::uint8) 90) });
        expect (hasNoteOn (out[0], 60) && ! hasNoteOn (out[1], 60) && ! hasNoteOn (out[2], 60),
                "a held pitch retriggers on its own output");
        expect (hasNoteOn (out[1], 67), "the retrigger did not advance the turn: 67 takes Out 2");
        out = h.run ({ juce::MidiMessage::noteOff (1, 60) });
        expect (hasNoteOff (out[0], 60) && ! hasNoteOff (out[1], 60) && ! hasNoteOff (out[2], 60),
                "its Note Off still reaches Out 1 only");
    }

    void runBroadcastTest()
    {
        Harness h (3);
        h.set (P::keyParamBase + 2, 60.0f);
        h.set (P::keyParamBase + 3, 72.0f);

        const juce::uint8 sysexData[] = { 0x7E, 0x00, 0x06, 0x01 };
        const auto out = h.run ({ juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100),
                                  juce::MidiMessage::pitchWheel (1, 9000),
                                  juce::MidiMessage::aftertouchChange (1, 64, 50),
                                  juce::MidiMessage::createSysExMessage (sysexData, (int) sizeof (sysexData)) });

        for (int i = 0; i < 3; ++i)
        {
            bool bend = false, sysex = false;
            for (const auto& m : out[(size_t) i])
            {
                bend = bend || m.isPitchWheel();
                sysex = sysex || m.isSysEx();
            }
            expect (bend, "pitch bend reaches Out " + juce::String (i + 1));
            expect (sysex, "SysEx reaches Out " + juce::String (i + 1));
        }

        int aftertouch = 0;
        for (int i = 0; i < 3; ++i)
            for (const auto& m : out[(size_t) i])
                if (m.isAftertouch())
                    aftertouch += (i == 1 ? 1 : 100);
        expectEquals (aftertouch, 1, "poly aftertouch reaches only its note's output, Out 2");
    }

    void runShrinkForgetsOwnersTest()
    {
        Harness h (3);
        h.set (P::modeParamId, (float) P::Mode::RoundRobin);
        (void) h.run ({ juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100),
                        juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100),
                        juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100) });

        h.splitter.setOutputCount (2);
        const auto out = h.run ({ juce::MidiMessage::noteOff (1, 64) });
        expect (hasNoteOff (out[0], 64) && hasNoteOff (out[1], 64), "after a shrink a held note's Off broadcasts");
        expect (out[2].empty(), "nothing reaches the dropped Out 3");
    }

    void runOutputSerialGuardTest()
    {
        P splitter;
        splitter.prepareToPlay (48000.0, 64);
        splitter.setParamValue (P::keyParamBase + 2, 60.0f);
        MidiSplitterOutputProcessor out2 (splitter.getOutputs(), 1);

        juce::AudioBuffer<float> buffer (0, 64);
        juce::MidiBuffer in;
        in.addEvent (juce::MidiMessage::noteOn (1, 70, (juce::uint8) 100), 5);
        splitter.processBlock (buffer, in);

        juce::MidiBuffer pin;
        pin.addEvent (juce::MidiMessage::controllerEvent (1, 7, 1), 0);   // stands in for the ordering edge
        out2.processBlock (buffer, pin);
        expectEquals (pin.getNumEvents(), 1, "Out 2 emits exactly its routed note, nothing from its pin");
        for (const auto meta : pin)
        {
            expect (meta.getMessage().isNoteOn() && meta.getMessage().getNoteNumber() == 70);
            expectEquals (meta.samplePosition, 5, "sample position survives the hand-off");
        }

        // The splitter is suspended (frozen) this pass: no replay.
        juce::MidiBuffer next;
        out2.processBlock (buffer, next);
        expect (next.isEmpty(), "with no new routed block the output stays silent");
    }

    void runDescriptorTest()
    {
        ProjectController controller;
        const auto node = controller.addNode (NodeKind::MidiSplitter, { 10.0f, 20.0f });
        const auto* desc = controller.getGraphModel().getNodeDescriptor (node);
        expect (desc != nullptr, "MidiSplitter node should exist");
        if (desc == nullptr)
            return;

        expectEquals (nodeKindWireName (NodeKind::MidiSplitter), juce::String ("midiSplitter"));
        expectEquals (outputPortCount (*desc), 2, "starts with two outputs");
        expectEquals ((int) desc->params.size(), 7, "Mode plus Key/Velocity/Channel for each output");

        const auto* split = findParam (*desc, P::keyParamBase + 2);
        expect (split != nullptr && split->defaultValue == 60.0f, "Out 2 starts at middle C");
        const auto* channel = findParam (*desc, P::channelParamBase + 2);
        expect (channel != nullptr && channel->stepped && channel->defaultValue == 2.0f, "Out 2 starts on channel 2");

        const auto vt = ProjectState::nodeDescriptorToValueTree (*desc);
        const auto reloaded = ProjectState::nodeDescriptorFromValueTree (vt);
        expect (reloaded.kind == NodeKind::MidiSplitter, "kind survives the round-trip");
        expectEquals (outputPortCount (reloaded), 2);
        expectEquals ((int) reloaded.params.size(), 7);
        const auto* reloadedSplit = findParam (reloaded, P::keyParamBase + 2);
        expect (reloadedSplit != nullptr && reloadedSplit->defaultValue == 60.0f, "Out 2's split survives");
    }

    void runAddRemoveOutputTest()
    {
        ProjectController controller;
        auto& model = controller.getGraphModel();
        const auto& graph = model.getAudioProcessorGraph();

        const auto source = controller.addNode (NodeKind::MidiVelocity, { 0.0f, 0.0f });
        const auto splitter = controller.addNode (NodeKind::MidiSplitter, { 100.0f, 0.0f });
        const auto sinkA = controller.addNode (NodeKind::MidiVelocity, { 200.0f, 0.0f });
        const auto sinkB = controller.addNode (NodeKind::MidiVelocity, { 200.0f, 100.0f });

        expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 1)) != nullptr
                    && graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 2)) != nullptr,
                "each declared output has its hidden node");

        expect (controller.connectEdge (source, 2, splitter, P::midiInPortId) != invalidEdgeId);
        expect (controller.addMidiSplitterOutput (splitter), "grow to 3");
        controller.undo (44100.0, 512);
        expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 3)) == nullptr
                    && outputPortCount (*model.getNodeDescriptor (splitter)) == 2,
                "undoing the add drops Out 3 and its hidden node");
        controller.redo (44100.0, 512);
        expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 3)) != nullptr,
                "Out 3 gets a hidden node");

        const auto* desc = model.getNodeDescriptor (splitter);
        const auto* key3 = desc != nullptr ? findParam (*desc, P::keyParamBase + 3) : nullptr;
        expect (key3 != nullptr && key3->defaultValue == 72.0f, "Out 3's split continues an octave above Out 2's");

        // Out 3 carries a distinctive split, then Out 2 is removed.
        controller.setParam (splitter, P::keyParamBase + 3, 90.0f);
        const auto modPort = controller.setControlTarget (splitter, P::keyParamBase + 3, true);
        expect (modPort.has_value() && modPort->id > P::midiInPortId, "a mod port never takes an output or MIDI In id");
        const auto edgeOut2 = controller.connectEdge (splitter, 2, sinkA, 1);
        const auto edgeOut3 = controller.connectEdge (splitter, 3, sinkB, 1);
        expect (edgeOut2 != invalidEdgeId && edgeOut3 != invalidEdgeId);

        expect (! controller.removeMidiSplitterOutput (splitter, 7), "an unknown port is refused");
        expect (controller.removeMidiSplitterOutput (splitter, 2), "remove Out 2");

        desc = model.getNodeDescriptor (splitter);
        expect (desc != nullptr && outputPortCount (*desc) == 2, "back to two outputs");
        if (desc == nullptr)
            return;

        const auto* shiftedKey = findParam (*desc, P::keyParamBase + 2);
        expect (shiftedKey != nullptr && shiftedKey->defaultValue == 90.0f, "old Out 3's split is now Out 2's");
        expect (findParam (*desc, P::keyParamBase + 3) == nullptr, "no Out 3 params remain");
        expect (shiftedKey != nullptr && shiftedKey->mappedControlPort == (modPort ? std::optional<PortId> (modPort->id) : std::nullopt),
                "the shifted split keeps its mod port");
        for (const auto& port : desc->ports)
            if (modPort.has_value() && port.id == modPort->id && port.direction == PortDirection::In)
                expectEquals (port.name, juce::String ("Out 2 Key Mod"), "the mod port is renamed with its param");
        expect (! model.containsEdge (edgeOut2), "the removed output's cable is gone");
        const auto* moved = model.getEdge (edgeOut3);
        expect (moved != nullptr && moved->fromPort == 2, "old Out 3's cable now leaves Out 2, same edge id");
        expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 3)) == nullptr,
                "the trailing hidden node is gone");
        expect (! controller.removeMidiSplitterOutput (splitter, 1), "two is the floor");

        controller.undo (44100.0, 512);
        desc = model.getNodeDescriptor (splitter);
        expect (desc != nullptr && outputPortCount (*desc) == 3, "undo restores three outputs");
        expect (model.containsEdge (edgeOut2), "undo restores the removed cable");
        const auto* restored = model.getEdge (edgeOut3);
        expect (restored != nullptr && restored->fromPort == 3, "undo puts the moved cable back on Out 3");
        expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, 3)) != nullptr,
                "undo rebuilds Out 3's hidden node");

        auto* live = dynamic_cast<P*> (model.getLiveProcessor (splitter));
        expect (live != nullptr && live->getOutputCount() == 3, "the live processor routes to three outputs again");

        controller.removeNode (splitter);
        for (PortId port = 1; port <= (PortId) P::maxOutputs; ++port)
            expect (graph.getNodeForId (GraphModel::toMidiSplitterOutputGraphNodeId (splitter, port)) == nullptr,
                    "removing the node drops every hidden output");
    }
};

static MidiSplitterProcessorTests midiSplitterProcessorTests;

} // namespace loom
