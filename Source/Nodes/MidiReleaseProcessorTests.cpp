#include "MidiReleaseProcessor.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "MidiSplitterProcessor.h"
#include "NodeKindTraits.h"

#include "../Graph/GraphModel.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace loom
{

namespace
{
    // A MIDI sink standing in for a hosted synth: records what reaches it.
    class RecordingSink final : public juce::AudioPluginInstance
    {
    public:
        RecordingSink() : juce::AudioPluginInstance (BusesProperties()) {}

        const juce::String getName() const override { return "RecordingSink"; }
        void fillInPluginDescription (juce::PluginDescription&) const override {}
        bool acceptsMidi() const override { return true; }
        bool producesMidi() const override { return false; }
        bool isMidiEffect() const override { return true; }
        double getTailLengthSeconds() const override { return 0.0; }
        void prepareToPlay (double, int) override {}
        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer& midi) override
        {
            for (const auto meta : midi)
                received.push_back (meta.getMessage());
        }
        using juce::AudioPluginInstance::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

        bool gotNoteOn (int pitch) const
        {
            return std::any_of (received.begin(), received.end(),
                                [pitch] (const auto& m) { return m.isNoteOn() && m.getNoteNumber() == pitch; });
        }

        bool gotNoteOff (int pitch) const
        {
            return std::any_of (received.begin(), received.end(),
                                [pitch] (const auto& m) { return m.isNoteOff() && m.getNoteNumber() == pitch; });
        }

        bool gotAllNotesOff() const
        {
            return std::any_of (received.begin(), received.end(), [] (const auto& m) { return m.isAllNotesOff(); });
        }

        std::vector<juce::MidiMessage> received;
    };

    // A plugin MIDI source: one Note On in its first block, then silence,
    // like a synth-side arp that dies before sending its Note Off.
    class HoldingSource final : public juce::AudioPluginInstance
    {
    public:
        HoldingSource() : juce::AudioPluginInstance (BusesProperties()) {}

        const juce::String getName() const override { return "HoldingSource"; }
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
            if (! sent)
                midi.addEvent (juce::MidiMessage::noteOn (1, 50, (juce::uint8) 100), 0);
            sent = true;
        }
        using juce::AudioPluginInstance::processBlock;

        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

        bool sent = false;
    };

    constexpr double sampleRate = 800.0;
    constexpr int blockSize = 200;   // a quarter beat at 60 BPM

    // A GraphModel with a looping PianoRoll whose notes start a quarter beat
    // in, past block 0's connect-time CC 123.
    struct Rig
    {
        GraphModel model;
        std::vector<RecordingSink*> sinks;

        Rig()
        {
            model.getTransportState().setSampleRate (sampleRate);
            model.getTransportState().setTempo (60.0);
        }

        void addRoll (NodeId id, std::vector<int> pitches)
        {
            NodeDescriptor roll;
            roll.id = id;
            roll.kind = NodeKind::PianoRoll;
            roll.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
            model.addNode (roll);

            std::vector<MidiNoteDescriptor> notes;
            for (const auto p : pitches)
                notes.push_back ({ p, 0.25, 6.0, 1.0f });
            model.setPianoRollPattern (id, notes, 8.0);
        }

        RecordingSink* addSink (NodeId id)
        {
            NodeDescriptor desc;
            desc.id = id;
            desc.kind = NodeKind::PluginInstance;
            desc.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
            auto instance = std::make_unique<RecordingSink>();
            auto* raw = instance.get();
            model.addPluginNode (desc, std::move (instance));
            sinks.push_back (raw);
            return raw;
        }

        void prepare()
        {
            auto& graph = model.getAudioProcessorGraph();
            graph.setPlayConfigDetails (0, 0, sampleRate, blockSize);
            graph.prepareToPlay (sampleRate, blockSize);
        }

        void run (int blocks)
        {
            juce::AudioBuffer<float> buffer (0, blockSize);
            for (int b = 0; b < blocks; ++b)
            {
                juce::MidiBuffer midi;
                model.getAudioProcessorGraph().processBlock (buffer, midi);
                model.getTransportState().advance (blockSize);
            }
        }

        void clearReceived()
        {
            for (auto* s : sinks)
                s->received.clear();
        }

        ~Rig() { model.getAudioProcessorGraph().releaseResources(); }
    };
} // namespace

class MidiReleaseProcessorTests final : public juce::UnitTest
{
public:
    MidiReleaseProcessorTests() : juce::UnitTest ("MidiReleaseProcessor", "Nodes") {}

    void runTest() override
    {
        beginTest ("MidiHeldNotes tracks Note On/Off (velocity 0 too), pedals, All Notes Off and Reset All Controllers");
        runHeldNotesTest();

        beginTest ("a release node sends one Note Off per held note and pedal offs once, then stays silent");
        runReleaseProcessorTest();

        beginTest ("disconnecting a MIDI cable mid-note sends the receiver its Note Off; the release node then retires");
        runDisconnectReleasesTest();

        beginTest ("removing a MIDI source node mid-note releases its receivers");
        runRemoveSourceReleasesTest();

        beginTest ("removing a MIDI Splitter output mid-note releases what that output held");
        runSplitterOutputRemovalReleasesTest();

        beginTest ("a release only touches the removed cable's notes, never another cable's into the same receiver");
        runReleaseIsPerCableTest();

        beginTest ("connecting a second cable into a receiver leaves the first cable's notes alone (no CC 123)");
        runNewCableKeepsOtherNotesTest();

        beginTest ("replacing a plugin that feeds MIDI releases what its old instance held downstream");
        runReplacedSourceReleasesTest();

        beginTest ("clear() keeping a live plugin still releases what its MIDI cables held");
        runClearKeepsPluginReleasesTest();
    }

private:
    void runHeldNotesTest()
    {
        MidiHeldNotes held;
        held.observe (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        held.observe (juce::MidiMessage::noteOn (2, 100, (juce::uint8) 100));
        held.observe (juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100));
        held.observe (juce::MidiMessage::noteOn (1, 62, (juce::uint8) 0));   // a Note Off in disguise
        held.observe (juce::MidiMessage::controllerEvent (3, 64, 127));
        held.observe (juce::MidiMessage::controllerEvent (3, 66, 100));
        held.observe (juce::MidiMessage::pitchWheel (4, 10000));

        expect (held.heldCount (0, 60) == 1 && held.heldCount (1, 100) == 1, "Note Ons are counted");
        expect (held.heldCount (0, 62) == 0, "a velocity-0 Note On releases its note");
        expect (held.isSustainDown (2) && held.isSostenutoDown (2), "pedals down on channel 3");
        expect (held.isBent (3), "a bend away from centre is recorded");

        held.observe (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100));
        held.observe (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100));
        held.observe (juce::MidiMessage::noteOff (1, 64));
        expectEquals (held.heldCount (0, 64), 1, "two Note Ons need two Offs");

        held.observe (juce::MidiMessage::allNotesOff (1));
        expect (held.heldCount (0, 60) == 0 && held.heldCount (0, 64) == 0 && held.heldCount (1, 100) == 1,
                "All Notes Off clears only its channel");

        held.observe (juce::MidiMessage::controllerEvent (3, 121, 0));
        held.observe (juce::MidiMessage::controllerEvent (4, 121, 0));
        expect (! held.isSustainDown (2) && ! held.isSostenutoDown (2) && ! held.isBent (3),
                "Reset All Controllers lifts the pedals and centres the bend");
    }

    void runReleaseProcessorTest()
    {
        auto held = std::make_shared<MidiHeldNotes>();
        held->observe (juce::MidiMessage::noteOn (1, 0, (juce::uint8) 100));
        held->observe (juce::MidiMessage::noteOn (1, 127, (juce::uint8) 100));
        held->observe (juce::MidiMessage::noteOn (16, 64, (juce::uint8) 100));
        held->observe (juce::MidiMessage::controllerEvent (16, 64, 127));

        MidiReleaseProcessor release (held);
        expect (! release.isFinished());

        juce::AudioBuffer<float> buffer (0, 64);
        juce::MidiBuffer midi;
        release.processBlock (buffer, midi);

        int noteOffs = 0, sustainOffs = 0;
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            expectEquals (meta.samplePosition, 0, "everything goes out at sample 0");
            if (m.isNoteOff())
            {
                ++noteOffs;
                expect ((m.getChannel() == 1 && (m.getNoteNumber() == 0 || m.getNoteNumber() == 127))
                            || (m.getChannel() == 16 && m.getNoteNumber() == 64),
                        "only held notes are released, on their own channel");
            }
            if (m.isSustainPedalOff())
            {
                ++sustainOffs;
                expectEquals (m.getChannel(), 16);
            }
        }
        expectEquals (noteOffs, 3, "one Note Off per held note, including pitches 0 and 127");
        expectEquals (sustainOffs, 1, "Sustain Off where the pedal was down");
        expect (release.isFinished(), "finished after its block");

        juce::MidiBuffer again;
        release.processBlock (buffer, again);
        expect (again.isEmpty(), "a second block sends nothing");
    }

    void runDisconnectReleasesTest()
    {
        Rig rig;
        rig.addRoll (1, { 60 });
        auto* sink = rig.addSink (2);
        const auto edge = rig.model.connect (1, 1, 2, 1);
        expect (edge != invalidEdgeId);

        const auto nodesBefore = rig.model.getAudioProcessorGraph().getNumNodes();
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (60) && ! sink->gotNoteOff (60), "60 is sounding at the receiver");

        rig.clearReceived();
        rig.model.disconnect (edge);
        expectEquals (rig.model.getPendingMidiReleaseCount(), 1, "one release node in flight");
        rig.run (1);
        expect (sink->gotNoteOff (60), "the receiver gets 60's Note Off on the next block");
        expect (! sink->gotAllNotesOff(), "an exact Note Off, not a blanket CC 123");

        rig.model.retireFinishedMidiReleases();
        expectEquals (rig.model.getPendingMidiReleaseCount(), 0, "the fired release retires");
        expectEquals (rig.model.getAudioProcessorGraph().getNumNodes(), nodesBefore - 1,
                      "only the edge's tap is gone; no release node lingers");
    }

    void runRemoveSourceReleasesTest()
    {
        Rig rig;
        rig.addRoll (1, { 64 });
        auto* sink = rig.addSink (2);
        expect (rig.model.connect (1, 1, 2, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (64));

        rig.clearReceived();
        rig.model.removeNode (1);
        rig.run (1);
        expect (sink->gotNoteOff (64), "deleting the source node releases its held note");
    }

    void runSplitterOutputRemovalReleasesTest()
    {
        using P = MidiSplitterProcessor;
        Rig rig;
        rig.addRoll (1, { 80 });

        NodeDescriptor splitter;
        splitter.id = 2;
        splitter.kind = NodeKind::MidiSplitter;
        nodeKindTraits (NodeKind::MidiSplitter).buildDescriptor (splitter);
        rig.model.addNode (splitter);
        expect (rig.model.addMidiSplitterOutput (2), "Out 3 splits from 72 up");

        auto* sink = rig.addSink (3);
        expect (rig.model.connect (1, 1, 2, P::midiInPortId) != invalidEdgeId);
        expect (rig.model.connect (2, 3, 3, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (80), "80 reaches the sink through Out 3");

        rig.clearReceived();
        expect (rig.model.removeMidiSplitterOutput (2, 3));
        rig.run (1);
        expect (sink->gotNoteOff (80), "removing Out 3 releases the note it was holding");
    }

    void runReleaseIsPerCableTest()
    {
        Rig rig;
        rig.addRoll (1, { 60 });
        rig.addRoll (2, { 67 });
        auto* sink = rig.addSink (3);
        const auto edgeA = rig.model.connect (1, 1, 3, 1);
        expect (edgeA != invalidEdgeId && rig.model.connect (2, 1, 3, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (60) && sink->gotNoteOn (67));

        rig.clearReceived();
        rig.model.disconnect (edgeA);
        rig.run (2);
        expect (sink->gotNoteOff (60), "the removed cable's note is released");
        expect (! sink->gotNoteOff (67), "the other cable's held note keeps sounding");
    }

    void runNewCableKeepsOtherNotesTest()
    {
        Rig rig;
        rig.addRoll (1, { 60 });
        rig.addRoll (2, { 67 });
        auto* sink = rig.addSink (3);
        expect (rig.model.connect (1, 1, 3, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (60));

        rig.clearReceived();
        expect (rig.model.connect (2, 1, 3, 1) != invalidEdgeId);
        rig.run (2);
        expect (! sink->gotAllNotesOff(), "a new cable must not send All Notes Off into a shared receiver");
        expect (! sink->gotNoteOff (60), "the first cable's note keeps sounding");
    }

    void runReplacedSourceReleasesTest()
    {
        Rig rig;
        NodeDescriptor desc;
        desc.id = 1;
        desc.kind = NodeKind::PluginInstance;
        desc.ports.push_back ({ 1, "MIDI Out", PortKind::Midi, PortDirection::Out, 0 });
        rig.model.addPluginNode (desc, std::make_unique<HoldingSource>());
        auto* sink = rig.addSink (2);
        expect (rig.model.connect (1, 1, 2, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (50));

        rig.clearReceived();
        auto fresh = std::make_unique<HoldingSource>();
        fresh->sent = true;   // the new instance knows nothing of the old note
        fresh->prepareToPlay (sampleRate, blockSize);
        rig.model.replaceLiveProcessor (1, std::move (fresh));
        rig.run (2);
        expect (sink->gotNoteOff (50), "the receiver is released, not left holding the old instance's note");
    }

    void runClearKeepsPluginReleasesTest()
    {
        Rig rig;
        rig.addRoll (1, { 72 });
        auto* sink = rig.addSink (2);
        expect (rig.model.connect (1, 1, 2, 1) != invalidEdgeId);
        rig.prepare();
        rig.run (2);
        expect (sink->gotNoteOn (72));

        rig.clearReceived();
        rig.model.clear ({ 2 });
        expectEquals (rig.model.getPendingMidiReleaseCount(), 1, "a release aimed at the kept plugin");
        rig.run (1);
        expect (sink->gotNoteOff (72), "the kept plugin is released, not left hanging");
    }
};

static MidiReleaseProcessorTests midiReleaseProcessorTests;

} // namespace loom
