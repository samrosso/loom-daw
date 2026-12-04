#include "ProjectFileContents.h"

#include "MidiFileIO.h"
#include "ProjectController.h"
#include "../Nodes/SamplerProcessor.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 256;

    struct TempFolder
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomProjectContentsTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };

        TempFolder() { dir.createDirectory(); }
        ~TempFolder() { dir.deleteRecursively(); }

        [[nodiscard]] juce::File project() const { return dir.getChildFile ("source.loomproj"); }
    };

    void writeWavFile (const juce::File& file)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        const auto options = juce::AudioFormatWriterOptions{}
                                  .withSampleRate (44100.0)
                                  .withNumChannels (1)
                                  .withBitsPerSample (16);
        auto writer = format.createWriterFor (stream, options);

        juce::AudioBuffer<float> buffer (1, 100);
        buffer.clear();
        writer->writeFromAudioSampleBuffer (buffer, 0, 100);
    }

    int countNodes (const ProjectController& controller, NodeKind kind)
    {
        const auto& nodes = controller.getGraphModel().getAllNodes();
        return (int) std::count_if (nodes.begin(), nodes.end(),
                                    [kind] (const auto& entry) { return entry.second.kind == kind; });
    }

    const ProjectContentItem* findItem (const std::vector<ProjectContentItem>& items, NodeId id)
    {
        const auto it = std::find_if (items.begin(), items.end(),
                                      [id] (const ProjectContentItem& item) { return item.id == id; });
        return it != items.end() ? &*it : nullptr;
    }
}

/**
    The two halves of the Files tab's project browsing: reading a .loomproj
    on disk without opening it, and copying picked nodes out of one.
*/
class ProjectFileContentsTests final : public juce::UnitTest
{
public:
    ProjectFileContentsTests() : juce::UnitTest ("ProjectFileContents", "Loom") {}

    void runTest() override
    {
        beginTest ("readProjectContents lists nodes with their group parent, without Group Input/Output");
        runContentsTest();

        beginTest ("importNodesFromProject copies picked nodes, keeps wires between them, drops wires to the rest");
        runImportKeepsInternalEdgesTest();

        beginTest ("importNodesFromProject brings a Group's subtree, and a picked member only once");
        runImportGroupTest();

        beginTest ("importNodesFromProject restores a Sampler's sample, still one undo step");
        runImportSamplerTest();

        beginTest ("createPianoRollFromMidi makes one named node holding the notes, one undo step");
        runPianoRollFromMidiTest();
    }

private:
    void runContentsTest()
    {
        TempFolder temp;
        ProjectController source;

        const auto gain = source.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto pan = source.addNode (NodeKind::Pan, { 100.0f, 0.0f });
        source.renameNode (pan, "Wide");
        const auto group = source.createGroup ({ gain }, "Drums");
        expect (source.saveProjectToFile (temp.project()));

        const auto items = readProjectContents (temp.project());
        expect (items.has_value(), "a real project should parse");
        if (! items.has_value())
            return;

        const auto* gainItem = findItem (*items, gain);
        const auto* panItem = findItem (*items, pan);
        const auto* groupItem = findItem (*items, group);
        expect (gainItem != nullptr && panItem != nullptr && groupItem != nullptr);
        if (gainItem == nullptr || panItem == nullptr || groupItem == nullptr)
            return;

        expectEquals (gainItem->kind, juce::String ("gain"));
        expectEquals (gainItem->parentGroupId, group, "a member names its Group");
        expectEquals (panItem->name, juce::String ("Wide"), "the user's label comes through");
        expectEquals (panItem->parentGroupId, static_cast<NodeId> (invalidNodeId));
        expectEquals (groupItem->kind, juce::String ("group"));
        expect (std::none_of (items->begin(), items->end(), [] (const ProjectContentItem& item)
                              { return item.kind == "groupInput" || item.kind == "groupOutput"; }),
                "a Group's own boundary nodes are not something to pick");
    }

    void runImportKeepsInternalEdgesTest()
    {
        TempFolder temp;
        ProjectController source;
        const auto gain = source.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto pan = source.addNode (NodeKind::Pan, { 100.0f, 0.0f });
        const auto left = source.addNode (NodeKind::Gain, { 200.0f, 0.0f });
        source.setParam (gain, 1, -6.0f);
        expect (source.connectEdge (gain, 2, pan, 1) != invalidEdgeId);
        expect (source.connectEdge (pan, 2, left, 1) != invalidEdgeId);
        expect (source.saveProjectToFile (temp.project()));

        ProjectController target;
        const auto gainsBefore = countNodes (target, NodeKind::Gain);
        const auto edgesBefore = target.getGraphModel().getAllEdges().size();

        const auto newIds = target.importNodesFromProject (temp.project(), { gain, pan }, { 0.0f, 0.0f }, invalidNodeId,
                                                           testSampleRate, testBlockSize);
        expectEquals ((int) newIds.size(), 2);
        expectEquals (countNodes (target, NodeKind::Gain), gainsBefore + 1, "the unpicked Gain stays behind");
        expectEquals ((int) target.getGraphModel().getAllEdges().size(), (int) edgesBefore + 1,
                      "the wire between the two picks survives, the one out to the unpicked node does not");

        NodeId newGain = invalidNodeId;
        for (const auto id : newIds)
            if (target.getGraphModel().getNodeDescriptor (id)->kind == NodeKind::Gain)
                newGain = id;

        expect (newGain != invalidNodeId);
        if (newGain != invalidNodeId)
            expectEquals (target.getGraphModel().getNodeDescriptor (newGain)->params[0].defaultValue, -6.0f,
                          "a copied node keeps its saved param values");
    }

    void runImportGroupTest()
    {
        TempFolder temp;
        ProjectController source;
        const auto gain = source.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto pan = source.addNode (NodeKind::Pan, { 100.0f, 0.0f });
        const auto group = source.createGroup ({ gain, pan }, "Chain");
        expect (source.connectEdge (gain, 2, pan, 1) != invalidEdgeId);
        expect (source.saveProjectToFile (temp.project()));

        ProjectController target;
        const auto gainsBefore = countNodes (target, NodeKind::Gain);
        const auto edgesBefore = target.getGraphModel().getAllEdges().size();

        const auto newIds = target.importNodesFromProject (temp.project(), { gain, group }, { 50.0f, 50.0f }, invalidNodeId,
                                                           testSampleRate, testBlockSize);
        expectEquals ((int) newIds.size(), 1, "the member picked with its Group is not a second top-level copy");
        if (newIds.size() != 1)
            return;

        const auto newGroup = newIds[0];
        const auto* desc = target.getGraphModel().getNodeDescriptor (newGroup);
        expect (desc != nullptr && desc->kind == NodeKind::Group);
        expectEquals (countNodes (target, NodeKind::Gain), gainsBefore + 1, "exactly one Gain copy");
        expectEquals (countNodes (target, NodeKind::GroupInput), 1, "the Group keeps its own boundary nodes");
        expectEquals (countNodes (target, NodeKind::GroupOutput), 1);
        expectEquals ((int) target.getGraphModel().getAllEdges().size(), (int) edgesBefore + 1, "the internal wire came along");

        int members = 0;
        for (const auto& [id, node] : target.getGraphModel().getAllNodes())
            if (node.parentGroupId == newGroup && node.kind != NodeKind::GroupInput && node.kind != NodeKind::GroupOutput)
                ++members;

        expectEquals (members, 2, "both members hang off the NEW group");
    }

    void runImportSamplerTest()
    {
        TempFolder temp;
        const auto wav = temp.dir.getChildFile ("kick.wav");
        writeWavFile (wav);

        ProjectController source;
        const auto gain = source.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto sampler = source.addNode (NodeKind::Sampler, { 100.0f, 0.0f });
        expect (source.loadSample (sampler, wav));
        expect (source.saveProjectToFile (temp.project()));

        ProjectController target;
        const auto nodesBefore = target.getGraphModel().getAllNodes().size();
        // The Sampler second: it used to open an undo step of its own mid-restore.
        const auto newIds = target.importNodesFromProject (temp.project(), { gain, sampler }, {}, invalidNodeId,
                                                           testSampleRate, testBlockSize);
        expectEquals ((int) newIds.size(), 2);

        NodeId newSampler = invalidNodeId;
        for (const auto id : newIds)
            if (target.getGraphModel().getNodeDescriptor (id)->kind == NodeKind::Sampler)
                newSampler = id;

        expect (newSampler != invalidNodeId);
        if (newSampler == invalidNodeId)
            return;

        expectEquals (target.getGraphModel().getNodeDescriptor (newSampler)->samplePath, wav.getFullPathName());
        expect (dynamic_cast<SamplerProcessor*> (target.getGraphModel().getLiveProcessor (newSampler)) != nullptr);

        expect (target.dumpProjectXml().contains (wav.getFileName()), "the sample path reached the project tree");

        target.undo (testSampleRate, testBlockSize);
        expectEquals ((int) target.getGraphModel().getAllNodes().size(), (int) nodesBefore, "one undo removes both nodes");
    }

    void runPianoRollFromMidiTest()
    {
        TempFolder temp;
        const auto midi = temp.dir.getChildFile ("Bass Line.mid");

        MidiNoteDescriptor note;
        note.pitch = 60;
        note.velocity = 0.8f;
        note.startBeat = 1.0;
        note.lengthBeats = 2.0;
        expect (writePatternToMidiFile (midi, { note }, 4.0));

        ProjectController target;
        const auto nodesBefore = target.getGraphModel().getAllNodes().size();

        const auto id = target.createPianoRollFromMidi (midi, { 40.0f, 60.0f }, invalidNodeId);
        expect (id != invalidNodeId);
        const auto* desc = target.getGraphModel().getNodeDescriptor (id);
        expect (desc != nullptr && desc->kind == NodeKind::PianoRoll);
        if (desc == nullptr)
            return;

        expectEquals (desc->name, juce::String ("Bass Line"));
        expectEquals ((int) desc->midiNotes.size(), 1);
        expectEquals (desc->canvasPosition.x, 40.0f);

        target.undo (testSampleRate, testBlockSize);
        expectEquals ((int) target.getGraphModel().getAllNodes().size(), (int) nodesBefore, "one undo removes the node");
    }
};

static ProjectFileContentsTests projectFileContentsTests;

} // namespace loom
