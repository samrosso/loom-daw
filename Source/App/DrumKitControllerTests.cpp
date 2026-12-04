#include "FreezeRenderer.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "ProjectController.h"
#include "../Midi/MidiMappingManager.h"
#include "../Nodes/DrumKitProcessor.h"
#include "../Nodes/DrumPatternProcessor.h"
#include "../Nodes/NodeKindTraits.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <memory>
#include <set>

/*  ProjectController's Drum Kit and Drum Pattern edits, spec tests 12 to 17
    and 21 to 22. Kept beside ProjectControllerTests.cpp rather than inside
    it, the ProjectControllerFreeze.cpp split. */

namespace loom
{

namespace
{
    using DK = DrumKitProcessor;
    using DP = DrumPatternProcessor;

    constexpr double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    struct TempFolder
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getNonexistentChildFile ("LoomDrumKitTest", "") };
        TempFolder() { dir.createDirectory(); }
        ~TempFolder() { dir.deleteRecursively(); }
    };

    juce::File writeConstantWav (const juce::File& file, float level, int lengthSamples = 44100)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        const auto options = juce::AudioFormatWriterOptions {}
                                 .withSampleRate (sampleRate)
                                 .withNumChannels (1)
                                 .withBitsPerSample (24);
        auto writer = format.createWriterFor (stream, options);
        jassert (writer != nullptr);

        juce::AudioBuffer<float> buffer (1, lengthSamples);
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, level);
        writer->writeFromAudioSampleBuffer (buffer, 0, lengthSamples);
        return file;
    }

    const PortDescriptor* findPort (const NodeDescriptor& d, PortId id)
    {
        for (const auto& p : d.ports)
            if (p.id == id)
                return &p;
        return nullptr;
    }

    const ParamDescriptor* findParam (const NodeDescriptor& d, uint32_t id)
    {
        for (const auto& p : d.params)
            if (p.id == id)
                return &p;
        return nullptr;
    }

    // Every audio channel wired out of `from`. Each edge runs through its own
    // LevelTapProcessor, so the destination is the tap, not the far node.
    std::set<int> sourceChannelsFrom (ProjectController& controller, NodeId from)
    {
        std::set<int> channels;
        for (const auto& c : controller.getAudioProcessorGraph().getConnections())
            if (c.source.nodeID == juce::AudioProcessorGraph::NodeID { (juce::uint32) from }
                && c.source.channelIndex != juce::AudioProcessorGraph::midiChannelIndex)
                channels.insert (c.source.channelIndex);
        return channels;
    }

    juce::var bridgeState (const NodeDescriptor& d)
    {
        auto* obj = new juce::DynamicObject();
        nodeKindTraits (d.kind).writeBridgeState (d, *obj, false);
        return juce::var (obj);
    }

    MidiNoteDescriptor hit (int lane, int step, double stepBeats = 0.25)
    {
        return { DP::firstNote + lane, step * stepBeats, stepBeats, 1.0f };
    }
}

class DrumKitControllerTests final : public juce::UnitTest
{
public:
    DrumKitControllerTests() : juce::UnitTest ("DrumKitController", "Loom") {}

    void runTest() override
    {
        beginTest ("setDrumPadOutput adds port 100 + i; Mix removes it and its edges; undo restores both");
        runOutputPortTest();

        beginTest ("exposing pads 3 then 1, then hiding 3, leaves pad 1's edge on its own channels");
        runPortChannelStabilityTest();

        beginTest ("renameDrumPad renames pad, params and port; mappings and control targets still work");
        runRenameTest();

        beginTest ("paths, names, params and pad ports survive save and load; a missing file shows missing");
        runPersistenceTest();

        beginTest ("freezing a subgraph fed by a pad port renders the pad's audio");
        runFreezeFromPadPortTest();

    }

private:
    void runOutputPortTest()
    {
        ProjectController controller;
        auto& model = controller.getGraphModel();
        const auto kit = controller.addNode (NodeKind::DrumKit, { 0.0f, 0.0f });
        const auto gain = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });

        expect (controller.setDrumPadOutput (kit, 2, true));
        const auto* d = model.getNodeDescriptor (kit);
        const auto* port = findPort (*d, DK::padPortId (2));
        expect (port != nullptr, "port 102 exists");
        if (port != nullptr)
        {
            expectEquals (port->name, juce::String ("Pad 3 Out"));
            expect (port->kind == PortKind::Audio && port->direction == PortDirection::Out && port->channels == 2);
        }

        const auto edge = controller.connectEdge (kit, DK::padPortId (2), gain, 1);
        expect (edge != invalidEdgeId);
        expect (sourceChannelsFrom (controller, kit) == std::set<int> { 6, 7 }, "pad 2 lives on channels 6/7");

        expect (controller.setDrumPadOutput (kit, 2, false));
        expect (findPort (*model.getNodeDescriptor (kit), DK::padPortId (2)) == nullptr, "port removed");
        expect (! model.containsEdge (edge), "its edge removed");

        controller.undo (sampleRate, blockSize);
        expect (findPort (*model.getNodeDescriptor (kit), DK::padPortId (2)) != nullptr, "undo restores the port");
        expect (model.containsEdge (edge), "undo restores the edge");
        expect (sourceChannelsFrom (controller, kit) == std::set<int> { 6, 7 }, "on the same channels");
    }

    void runPortChannelStabilityTest()
    {
        ProjectController controller;
        auto& model = controller.getGraphModel();
        const auto kit = controller.addNode (NodeKind::DrumKit, { 0.0f, 0.0f });
        const auto gainA = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });
        const auto gainB = controller.addNode (NodeKind::Gain, { 200.0f, 100.0f });

        expect (controller.setDrumPadOutput (kit, 3, true));
        expect (controller.setDrumPadOutput (kit, 1, true));
        const auto edge3 = controller.connectEdge (kit, DK::padPortId (3), gainA, 1);
        const auto edge1 = controller.connectEdge (kit, DK::padPortId (1), gainB, 1);
        expect (edge3 != invalidEdgeId && edge1 != invalidEdgeId);

        expect (controller.setDrumPadOutput (kit, 3, false));
        expect (! model.containsEdge (edge3));
        expect (model.containsEdge (edge1));
        expect (sourceChannelsFrom (controller, kit) == std::set<int> { 4, 5 }, "pad 1 still on channels 4/5");
    }

    void runRenameTest()
    {
        TempFolder temp;
        ProjectController controller;
        auto& model = controller.getGraphModel();
        const auto kit = controller.addNode (NodeKind::DrumKit, { 0.0f, 0.0f });
        expect (controller.loadDrumPadSample (kit, 0, writeConstantWav (temp.dir.getChildFile ("kick.wav"), 0.5f)));
        expectEquals (findParam (*model.getNodeDescriptor (kit), DK::paramId (0, DK::tuneLocal))->name,
                      juce::String ("kick Tune"), "the name defaults to the file name");

        expect (controller.setDrumPadOutput (kit, 0, true));
        const auto gainId = DK::paramId (0, DK::gainLocal);
        const auto modePort = controller.setControlTarget (kit, gainId, true);
        expect (modePort.has_value(), "Gain can be a modulation target");
        if (modePort.has_value())
            expect (modePort->id > DK::padPortId (DK::numPads - 1), "minted ports skip the pad port range");

        expect (controller.renameDrumPad (kit, 0, "Snare"));
        const auto* d = model.getNodeDescriptor (kit);
        expectEquals (d->drumPads[0].name, juce::String ("Snare"));
        for (const auto local : { DK::gainLocal, DK::tuneLocal, DK::outputLocal })
            expect (findParam (*d, DK::paramId (0, local))->name.startsWith ("Snare "), "param renamed");
        expectEquals (findPort (*d, DK::padPortId (0))->name, juce::String ("Snare Out"));

        const auto* gainParam = findParam (*d, gainId);
        expect (gainParam->mappedControlPort.has_value() && findPort (*d, *gainParam->mappedControlPort) != nullptr,
                "the control target survives");
        expectEquals (findPort (*d, *gainParam->mappedControlPort)->name, juce::String ("Snare Gain Mod"));

        // A MIDI mapping keys on the param id, so it still lands.
        MidiMapping mapping;
        mapping.targetNodeId = kit;
        mapping.targetParamId = DK::paramId (0, DK::modeLocal);
        mapping.momentary = true;
        (void) controller.applyMidiMappingValue (mapping, 1.0f);
        expectEquals (findParam (*model.getNodeDescriptor (kit), DK::paramId (0, DK::modeLocal))->defaultValue, 1.0f,
                      "the mapping still drives the renamed pad's Mode");

        controller.undo (sampleRate, blockSize);
        controller.undo (sampleRate, blockSize);
        expect (findParam (*model.getNodeDescriptor (kit), DK::paramId (0, DK::tuneLocal))->name.startsWith ("kick"),
                "undo brings the old name back");
    }

    void runPersistenceTest()
    {
        TempFolder temp;
        const auto project = temp.dir.getChildFile ("kit.loomproj");
        const auto kickFile = writeConstantWav (temp.dir.getChildFile ("kick.wav"), 0.5f);
        const auto hatFile = writeConstantWav (temp.dir.getChildFile ("hat.wav"), 0.25f);
        NodeId kit = invalidNodeId;

        {
            ProjectController controller;
            kit = controller.addNode (NodeKind::DrumKit, { 0.0f, 0.0f });
            expect (controller.loadDrumPadSample (kit, 0, kickFile));
            expect (controller.loadDrumPadSample (kit, 6, hatFile));
            expect (controller.renameDrumPad (kit, 6, "Closed Hat"));
            expect (controller.setDrumPadOutput (kit, 6, true));
            expect (controller.setDrumPadReverse (kit, 0, true));
            controller.setParam (kit, DK::paramId (0, DK::tuneLocal), -3.0f);
            controller.setParam (kit, DK::paramId (6, DK::chokeLocal), 2.0f);
            expect (controller.saveProjectToFile (project));
        }

        hatFile.deleteFile();

        ProjectController reloaded;
        expect (reloaded.loadProjectFromFile (project, sampleRate, blockSize));
        const auto* d = reloaded.getGraphModel().getNodeDescriptor (kit);
        expect (d != nullptr && d->kind == NodeKind::DrumKit);
        if (d == nullptr || d->kind != NodeKind::DrumKit)
            return;

        expectEquals (d->drumPads[0].samplePath, kickFile.getFullPathName());
        expectEquals (d->drumPads[6].samplePath, hatFile.getFullPathName(), "a missing file keeps its path");
        expectEquals (d->drumPads[6].name, juce::String ("Closed Hat"));
        expectEquals (findParam (*d, DK::paramId (0, DK::tuneLocal))->defaultValue, -3.0f);
        expectEquals (findParam (*d, DK::paramId (6, DK::chokeLocal))->defaultValue, 2.0f);
        expectEquals (findParam (*d, DK::paramId (0, DK::reverseLocal))->defaultValue, 1.0f);
        expect (findPort (*d, DK::padPortId (6)) != nullptr, "the pad port survives");
        expectEquals (findPort (*d, DK::padPortId (6))->name, juce::String ("Closed Hat Out"));

        const auto state = bridgeState (*d);
        const auto* pads = state["drumPads"].getArray();
        expect (pads != nullptr && pads->size() == kDrumKitPadCount);
        if (pads != nullptr && pads->size() == kDrumKitPadCount)
        {
            expect (! static_cast<bool> (pads->getReference (0)["missing"]));
            expect (static_cast<bool> (pads->getReference (6)["missing"]), "the deleted file shows missing");
            expectEquals (pads->getReference (6)["name"].toString(), juce::String ("Closed Hat"));
        }
    }

    void runFreezeFromPadPortTest()
    {
        TempFolder temp;
        ProjectController controller;
        auto& model = controller.getGraphModel();
        controller.getTransportState().setTempo (120.0);

        const auto pattern = controller.addNode (NodeKind::DrumPattern, { 0.0f, 0.0f });
        const auto kit = controller.addNode (NodeKind::DrumKit, { 200.0f, 0.0f });
        const auto gain = controller.addNode (NodeKind::Gain, { 400.0f, 0.0f });

        expect (controller.loadDrumPadSample (kit, 0, writeConstantWav (temp.dir.getChildFile ("kick.wav"), 0.5f)));
        expect (controller.setDrumPadOutput (kit, 0, true));
        expect (controller.connectEdge (pattern, 1, kit, DK::midiInPortId) != invalidEdgeId);
        expect (controller.connectEdge (kit, DK::padPortId (0), gain, 1) != invalidEdgeId);
        // Lane 0 on every beat of a one-bar pattern, held a full step: the
        // pad rings through the whole bar.
        expect (controller.setDrumPatternSteps (pattern, { hit (0, 0), hit (0, 4), hit (0, 8), hit (0, 12) }, 4.0));

        juce::String error;
        const auto plan = controller.planFreeze (gain, 0, 1, error);
        expect (plan.has_value(), error);
        if (! plan.has_value())
            return;

        FreezeRenderSettings s;
        s.target = gain;
        s.file = plan->file;
        s.sampleRate = sampleRate;
        s.startBeats = plan->startBeats;
        s.lengthBeats = plan->lengthBeats;
        const auto result = controller.getFreezeRenderer().runBlocking (s, 0, 2);
        expect (result.ok, result.error);

        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (new juce::FileInputStream (s.file), true));
        expect (reader != nullptr);
        if (reader != nullptr)
        {
            juce::AudioBuffer<float> audio ((int) reader->numChannels, (int) reader->lengthInSamples);
            reader->read (&audio, 0, audio.getNumSamples(), 0, true, true);

            // The Gain node's default level, read back from its own param.
            const auto* gainParam = findParam (*model.getNodeDescriptor (gain), 1);
            const float expectedLevel = 0.5f * juce::Decibels::decibelsToGain (gainParam != nullptr ? gainParam->defaultValue : 0.0f);

            const int mid = audio.getNumSamples() / 3;
            expectWithinAbsoluteError (audio.getSample (0, mid), expectedLevel, 0.01f,
                                       "the pad port's audio reaches the frozen render");
            expectWithinAbsoluteError (audio.getSample (1, mid), expectedLevel, 0.01f);
        }
        s.file.deleteFile();
    }

};

static DrumKitControllerTests drumKitControllerTests;

} // namespace loom
