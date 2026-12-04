#include "ProjectController.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"

#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>

namespace loom
{

namespace
{
    constexpr double testSampleRate = 44100.0;
    constexpr int testBlockSize = 512;

    // The CLAP fixture: ClapPluginFormat's state code is ours.
    juce::String testClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // VST3 fixture for autosave: it has an editor
    // and updates state synchronously.
    juce::String testPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }

    // Deletes its file on scope exit.
    struct TempProjectFile
    {
        juce::File file { juce::File::createTempFile (".loomproj") };
        ~TempProjectFile() { file.deleteFile(); }
    };

    // Redirects presets away from real user data.
    struct TempPresetsRoot
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomPresetTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };
        ~TempPresetsRoot() { dir.deleteRecursively(); }
    };

    // Deletes its file on scope exit.
    struct TempWavFile
    {
        juce::File file { juce::File::createTempFile (".wav") };
        ~TempWavFile() { file.deleteFile(); }
    };

    // A short constant mono WAV.
    void writeConstantWavFile (const juce::File& file, float level, double sampleRate, int lengthSamples = 4410)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());
        const auto options = juce::AudioFormatWriterOptions{}
                                  .withSampleRate (sampleRate)
                                  .withNumChannels (1)
                                  .withBitsPerSample (16);
        auto writer = format.createWriterFor (stream, options);
        jassert (writer != nullptr);

        juce::AudioBuffer<float> buffer (1, lengthSamples);
        buffer.clear();
        for (int i = 0; i < lengthSamples; ++i)
            buffer.setSample (0, i, level);

        writer->writeFromAudioSampleBuffer (buffer, 0, lengthSamples);
    }

    // Count of root <Node> children with `id`.
    // Anything but 1 means a corrupt tree.
    int countNodeChildrenWithId (const juce::String& xml, NodeId id)
    {
        auto doc = juce::XmlDocument::parse (xml);
        if (doc == nullptr)
            return -1;

        int count = 0;
        for (auto* child : doc->getChildIterator())
            if (child->hasTagName ("Node") && (NodeId) child->getIntAttribute ("id") == (int) id)
                ++count;

        return count;
    }
}

/**
    M8 acceptance, §7: save, quit, relaunch, load.

    "Relaunch" is a separate ProjectController instance.
    They share only a real file on disk.
*/
class ProjectPersistenceTests final : public juce::UnitTest
{
public:
    ProjectPersistenceTests() : juce::UnitTest ("ProjectPersistence", "Loom") {}

    void runTest() override
    {
        beginTest ("save/load round-trips topology, a native node's param, and a plugin's live state");
        runSaveLoadRoundTripTest();

        beginTest ("a loaded project's node ids don't collide with ones a fresh addNode() assigns afterward");
        runNextNodeIdAfterLoadTest();

        beginTest ("duplicateNode clones a plugin's exact internal state, not just its exposed macro value");
        runDuplicateClonesLivePluginStateTest();

        beginTest ("undo/redo does not reset a plugin's live parameters when a DIFFERENT node's edit is what's being undone/redone");
        runUndoRedoDoesNotResetUnrelatedPluginTest();

        beginTest ("save/load round-trips a nested group's structure, name, and Group Input/Output ports of mixed kinds exactly");
        runGroupRoundTripTest();

        beginTest ("save/load round-trips a value set via an OUTER group's mirror, through a re-exposed INNER "
                   "group's own mirror, onto the real member's own param");
        runNestedGroupExposedParamValueRoundTripTest();

        beginTest ("getCurrentProjectFile/isDirty track save/load and mutations - the autosave settings pass's own state");
        runDirtyTrackingTest();

        beginTest ("loading a project over an edited one drops the old undo history");
        runLoadClearsUndoHistoryTest();

        beginTest ("autosaveToFile writes asynchronously and only re-captures a plugin touched via the tree "
                   "or with its native editor open - an untouched, editor-closed plugin keeps its prior capture");
        runAutosaveIncrementalCaptureTest();

        beginTest ("M-MIDI.6: persistMidiMappings round-trips through save/load exactly, across separate instances");
        runMidiMappingsPersistRoundTripTest();

        beginTest ("Node presets: saveNodeAsPreset -> createNodeFromPreset round-trips a native node's full state");
        runPresetRoundTripGainTest();

        beginTest ("Node presets: saveNodeAsPreset -> createNodeFromPreset round-trips a plugin's exact internal "
                   "state, not just its exposed macro value");
        runPresetRoundTripPluginStateTest();

        beginTest ("Node presets: addNodeWithDefaultPreset materializes a kind's \"default\" preset when present "
                   "(one undo step) and falls back to a plain node when absent");
        runAddNodeWithDefaultPresetTest();

        beginTest ("Group presets: saveGroupAsPreset -> createGroupFromPreset round-trips a flat group's members, "
                   "an internal edge (reconnected between the NEW ids), an exposed-param mirror, and canvas layout "
                   "translated by the drop delta");
        runGroupPresetRoundTripFlatTest();

        beginTest ("Group presets: saveGroupAsPreset -> createGroupFromPreset recursively captures a nested "
                   "sub-group, and the nested group's own exposed-param mirror remaps to the new innermost member's id");
        runGroupPresetRoundTripNestedTest();

        beginTest ("Group presets: an edge to a node outside the group, and a MIDI mapping targeting a member, "
                   "are both absent from the saved file and harmlessly absent (no dangling reference, no crash) "
                   "after restore");
        runGroupPresetExcludesExternalStateTest();

        beginTest ("Group presets: restored node ids never collide with any id already live in the project, "
                   "even across two restores of the same preset file");
        runGroupPresetRestoreIdsDontCollideTest();

        beginTest ("duplicating a Sampler mirrors exactly ONE <Node> child into the tree, not a stale extra one "
                   "left behind by loadSample's own replaceNode");
        runDuplicateSamplerLeavesOneTreeNodeTest();

        beginTest ("a project file carrying two <Node> children with the same id loads as one live node "
                   "instead of crashing, and re-saves clean");
        runDuplicateNodeIdInFileLoadsCleanlyTest();
    }

private:
    void runSaveLoadRoundTripTest()
    {
        TempProjectFile tempFile;

        ProjectController saver;
        const auto gain = saver.addNode (NodeKind::Gain, { 5.0f, 6.0f });
        saver.setParam (gain, 1, juce::Decibels::gainToDecibels (0.25f));   // deliberately non-default.
        saver.setTempo (140.0);            // deliberately non-default.

        const auto pluginResult = saver.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 50.0f, 60.0f });
        expect (pluginResult.id != invalidNodeId, "fixture plugin should load: " + pluginResult.error);
        if (pluginResult.id == invalidNodeId)
            return;

        expect (! pluginResult.descriptor.params.empty());
        if (pluginResult.descriptor.params.empty())
            return;

        const auto levelParamId = pluginResult.descriptor.params[0].id;
        saver.mapParameter (pluginResult.id, levelParamId, true);

        auto* liveProcessor = saver.getGraphModel().getLiveProcessor (pluginResult.id);
        expect (liveProcessor != nullptr);
        if (liveProcessor == nullptr)
            return;

        liveProcessor->prepareToPlay (testSampleRate, testBlockSize);
        liveProcessor->getParameters().getUnchecked (static_cast<int> (levelParamId))->setValueNotifyingHost (0.1f);

        // Process a block so the plugin applies the value.
        // Else getStateInformation() returns the 0.5 default.
        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveProcessor->processBlock (pushBuffer, midi);
        }

        const auto edge = saver.connectEdge (gain, 2, pluginResult.id, 1);
        expect (edge != invalidEdgeId, "gain -> plugin edge should connect");

        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

        // --- "Quit, relaunch, load": a separate instance ---
        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");

        // Tempo lives on the root, so test its resync.
        expectWithinAbsoluteError (loader.getTempo(), 140.0, 1.0e-6,
                                   "the project's non-default tempo should survive the round trip");

        // 4 nodes: default Output and Mixer count too.
        const auto& loadedNodes = loader.getGraphModel().getAllNodes();
        expectEquals (loadedNodes.size(), (size_t) 4, "all four nodes (default Output + default Mixer + Gain + plugin) should be restored");
        expectEquals (loader.getGraphModel().getAllEdges().size(), (size_t) 2, "both edges (default Mixer->Output + gain->plugin) should be restored");

        const auto* loadedGainDesc = loader.getGraphModel().getNodeDescriptor (gain);
        expect (loadedGainDesc != nullptr, "the gain node should be restored under its original id");
        if (loadedGainDesc != nullptr)
            expectWithinAbsoluteError (loadedGainDesc->params[0].defaultValue, juce::Decibels::gainToDecibels (0.25f), 1.0e-5f,
                                       "the native node's non-default param value should survive the round trip");

        // Regression: live DSP once kept the constructor default.
        auto* reloadedGainProcessor = loader.getGraphModel().getLiveProcessor (gain);
        expect (reloadedGainProcessor != nullptr, "the gain node should have a live processor again after load");
        if (reloadedGainProcessor != nullptr)
        {
            reloadedGainProcessor->prepareToPlay (testSampleRate, testBlockSize);
            juce::AudioBuffer<float> gainBuffer (2, 256);
            juce::MidiBuffer gainMidi;

            // Render until GainProcessor's smoothing settles.
            // Refill: it processes in place.
            for (int block = 0; block < 10; ++block)
            {
                for (int i = 0; i < gainBuffer.getNumSamples(); ++i)
                {
                    gainBuffer.setSample (0, i, 1.0f);
                    gainBuffer.setSample (1, i, 1.0f);
                }
                reloadedGainProcessor->processBlock (gainBuffer, gainMidi);
            }

            expectWithinAbsoluteError (gainBuffer.getSample (0, 0), 0.25f, 1.0e-2f,
                                       "the reloaded native node's DSP should apply the restored 0.25 gain, not its unity default");
            reloadedGainProcessor->releaseResources();
        }

        auto* reloadedProcessor = loader.getGraphModel().getLiveProcessor (pluginResult.id);
        expect (reloadedProcessor != nullptr, "the plugin node should have a live processor again after load");
        if (reloadedProcessor == nullptr)
            return;

        // Host value: setStateInformation() must resync the cache.
        const auto reloadedValue = reloadedProcessor->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue();
        expectWithinAbsoluteError (reloadedValue, 0.1f, 1.0e-3f,
                                   "the reloaded plugin's own parameter value should read 0.1, not its 0.5 default");

        // DSP proof: check the gain actually applied.
        reloadedProcessor->prepareToPlay (testSampleRate, testBlockSize);
        juce::AudioBuffer<float> buffer (2, 256);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, 1.0f);
            buffer.setSample (1, i, 1.0f);
        }
        juce::MidiBuffer midi;
        reloadedProcessor->processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.1f, 1.0e-2f,
                                   "the reloaded plugin's DSP should apply the restored 0.1 gain, not its 0.5 default");
        expectWithinAbsoluteError (buffer.getSample (1, 0), 0.1f, 1.0e-2f);

        reloadedProcessor->releaseResources();
    }

    void runNextNodeIdAfterLoadTest()
    {
        TempProjectFile tempFile;

        // Default nodes take ids 1 and 2.
        ProjectController saver;
        saver.addNode (NodeKind::Gain, {});   // id 3.
        saver.addNode (NodeKind::Gain, {});   // id 4.
        expect (saver.saveProjectToFile (tempFile.file));

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize));

        const auto newId = loader.addNode (NodeKind::Gain, {});
        expect (newId == 5, "the next id after loading ids 1-4 must not collide with any of them");
    }

    // A plugin clone must carry its internal DSP state.
    // The CLAP value applies only after processBlock().
    void runDuplicateClonesLivePluginStateTest()
    {
        ProjectController controller;
        const auto pluginResult = controller.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 50.0f, 60.0f });
        expect (pluginResult.id != invalidNodeId, "fixture plugin should load: " + pluginResult.error);
        if (pluginResult.id == invalidNodeId)
            return;

        expect (! pluginResult.descriptor.params.empty());
        if (pluginResult.descriptor.params.empty())
            return;

        const auto levelParamId = pluginResult.descriptor.params[0].id;

        auto* liveSource = controller.getGraphModel().getLiveProcessor (pluginResult.id);
        expect (liveSource != nullptr);
        if (liveSource == nullptr)
            return;

        liveSource->prepareToPlay (testSampleRate, testBlockSize);
        liveSource->getParameters().getUnchecked (static_cast<int> (levelParamId))->setValueNotifyingHost (0.15f);

        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveSource->processBlock (pushBuffer, midi);
        }

        const auto copy = controller.duplicateNode (pluginResult.id, { 20.0f, 0.0f }, testSampleRate, testBlockSize);
        expect (copy != invalidNodeId, "duplicating a live plugin node should succeed");
        if (copy == invalidNodeId)
            return;

        auto* liveCopy = controller.getGraphModel().getLiveProcessor (copy);
        expect (liveCopy != nullptr, "the duplicate should have its own live processor");
        if (liveCopy == nullptr)
            return;

        // Host-side value: what the macro strip's knob reads.
        const auto copyHostValue = liveCopy->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue();
        expectWithinAbsoluteError (copyHostValue, 0.15f, 1.0e-3f,
                                   "the duplicate's own parameter value should match the source's, not the plugin's 0.5 default");

        // DSP proof of the cloned gain.
        liveCopy->prepareToPlay (testSampleRate, testBlockSize);
        juce::AudioBuffer<float> buffer (2, 256);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, 1.0f);
            buffer.setSample (1, i, 1.0f);
        }
        juce::MidiBuffer midi;
        liveCopy->processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.15f, 1.0e-2f,
                                   "the duplicate's DSP should apply the cloned 0.15 gain, not the plugin's 0.5 default");

        liveCopy->releaseResources();
        liveSource->releaseResources();

        // One undo step, with state in the tree too.
        expect (controller.canUndo());
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (copy), "a single undo() should remove the whole duplicate");
        expect (controller.getGraphModel().containsNode (pluginResult.id), "undo should not touch the original plugin node");

        controller.redo (testSampleRate, testBlockSize);
        auto* liveCopyAfterRedo = controller.getGraphModel().getLiveProcessor (copy);
        expect (liveCopyAfterRedo != nullptr, "redo should bring the duplicate's live processor back");
        if (liveCopyAfterRedo == nullptr)
            return;

        const auto redoneValue = liveCopyAfterRedo->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue();
        expectWithinAbsoluteError (redoneValue, 0.15f, 1.0e-3f,
                                   "redo must reload the duplicate with its captured state intact, not the plugin's default");
    }

    void runUndoRedoDoesNotResetUnrelatedPluginTest()
    {
        // Regression: undo once reset EVERY plugin's params.
        // A is edited but never saved.
        // Its pluginState stays empty. Undoing B ignores A.
        ProjectController controller;

        const auto pluginA = controller.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 0.0f, 0.0f });
        expect (pluginA.id != invalidNodeId, "fixture plugin A should load: " + pluginA.error);
        if (pluginA.id == invalidNodeId)
            return;
        expect (! pluginA.descriptor.params.empty());
        if (pluginA.descriptor.params.empty())
            return;

        const auto levelParamId = pluginA.descriptor.params[0].id;

        auto* liveA = controller.getGraphModel().getLiveProcessor (pluginA.id);
        expect (liveA != nullptr);
        if (liveA == nullptr)
            return;
        liveA->prepareToPlay (testSampleRate, testBlockSize);

        // Not a save, so pluginState stays empty.
        controller.setParam (pluginA.id, levelParamId, 0.15f);
        expectWithinAbsoluteError (liveA->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue(),
                                   0.15f, 1.0e-3f, "setParam should apply immediately to the live plugin");

        // CLAP queues the change until the next process().
        // Without this, captured state is stale.
        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveA->processBlock (pushBuffer, midi);
        }

        // A second undo step, unrelated to A.
        const auto pluginB = controller.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 100.0f, 0.0f });
        expect (pluginB.id != invalidNodeId, "fixture plugin B should load: " + pluginB.error);
        if (pluginB.id == invalidNodeId)
            return;

        // Undo B's load only.
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (pluginB.id), "undo should remove B");
        expect (controller.getGraphModel().containsNode (pluginA.id), "undo should not remove A");

        auto* liveAAfterUndo = controller.getGraphModel().getLiveProcessor (pluginA.id);
        expect (liveAAfterUndo != nullptr, "A should still have a live processor after an unrelated undo");
        if (liveAAfterUndo == nullptr)
            return;
        expectWithinAbsoluteError (liveAAfterUndo->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue(),
                                   0.15f, 1.0e-3f,
                                   "undoing B's load must not reset A's own live parameter back to the plugin's default");

        // Redo B's load. A must stay untouched.
        controller.redo (testSampleRate, testBlockSize);
        expect (controller.getGraphModel().containsNode (pluginB.id), "redo should bring B back");

        auto* liveAAfterRedo = controller.getGraphModel().getLiveProcessor (pluginA.id);
        expect (liveAAfterRedo != nullptr, "A should still have a live processor after an unrelated redo");
        if (liveAAfterRedo == nullptr)
            return;
        expectWithinAbsoluteError (liveAAfterRedo->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue(),
                                   0.15f, 1.0e-3f,
                                   "redoing B's load must not reset A's own live parameter back to the plugin's default");
    }

    void runGroupRoundTripTest()
    {
        TempProjectFile tempFile;

        ProjectController saver;
        const auto member = saver.addNode (NodeKind::Gain, {});
        const auto innerGroup = saver.createGroup ({ member }, "Inner");
        const auto outerGroup = saver.createGroup ({ innerGroup }, "Outer");

        NodeId innerInputId = invalidNodeId;
        for (const auto& [id, desc] : saver.getGraphModel().getAllNodes())
            if (desc.parentGroupId == innerGroup && desc.kind == NodeKind::GroupInput)
                innerInputId = id;
        expect (innerInputId != invalidNodeId, "the inner group should have an auto-created Group Input");
        if (innerInputId == invalidNodeId)
            return;

        const auto audioPortId = saver.addGroupPort (innerInputId, PortKind::Audio, "Audio Slot");
        const auto midiPortId = saver.addGroupPort (innerInputId, PortKind::Midi, "MIDI Slot");
        expect (audioPortId != 0 && midiPortId != 0, "both group ports should add successfully");

        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

        // --- "Quit, relaunch, load": a separate instance ---
        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");

        const auto* loadedMember = loader.getGraphModel().getNodeDescriptor (member);
        const auto* loadedInner = loader.getGraphModel().getNodeDescriptor (innerGroup);
        const auto* loadedOuter = loader.getGraphModel().getNodeDescriptor (outerGroup);
        const auto* loadedInnerInput = loader.getGraphModel().getNodeDescriptor (innerInputId);

        expect (loadedMember != nullptr && loadedInner != nullptr && loadedOuter != nullptr && loadedInnerInput != nullptr,
               "every node should be restored under its original id");
        if (loadedMember == nullptr || loadedInner == nullptr || loadedOuter == nullptr || loadedInnerInput == nullptr)
            return;

        expectEquals (loadedMember->parentGroupId, innerGroup, "the member's group membership should survive the round trip");
        expectEquals (loadedInner->parentGroupId, outerGroup,
                     "the nested group's own membership in the outer group should survive - this is the "
                     "case that would break if parentGroupId weren't persisted for every kind, not just Group");
        expectEquals (loadedInner->name, juce::String ("Inner"), "the inner group's name should survive");
        expectEquals (loadedOuter->name, juce::String ("Outer"), "the outer group's name should survive");

        expectEquals (loadedInnerInput->ports.size(), (size_t) 2, "both group-port kinds should survive");
        if (loadedInnerInput->ports.size() == 2)
        {
            expect (loadedInnerInput->ports[0].kind == PortKind::Audio, "the audio port's kind should survive");
            expectEquals (loadedInnerInput->ports[0].name, juce::String ("Audio Slot"), "the audio port's name should survive");
            expect (loadedInnerInput->ports[1].kind == PortKind::Midi, "the MIDI port's kind should survive");
            expectEquals (loadedInnerInput->ports[1].name, juce::String ("MIDI Slot"), "the MIDI port's name should survive");
        }

        // An empty Group round-trips cleanly too.
        expect (loadedOuter->ports.empty(), "the outer group's own (never-populated) port list should stay empty");
    }

    // A re-exposed mirror is two hops from the member.
    void runNestedGroupExposedParamValueRoundTripTest()
    {
        TempProjectFile tempFile;

        ProjectController saver;
        const auto member = saver.addNode (NodeKind::Gain, {});
        const auto inner = saver.createGroup ({ member }, "Inner");
        expect (inner != invalidNodeId);
        if (inner == invalidNodeId)
            return;

        const auto innerMirror = saver.setGroupParamExposed (member, 1, true);
        expect (innerMirror.has_value());
        if (! innerMirror.has_value())
            return;

        const auto outer = saver.createGroup ({ inner }, "Outer");
        expect (outer != invalidNodeId);
        if (outer == invalidNodeId)
            return;

        const auto outerMirror = saver.setGroupParamExposed (inner, innerMirror->id, true);
        expect (outerMirror.has_value());
        if (! outerMirror.has_value())
            return;

        // Drag only the OUTER group's own knob.
        saver.setParam (outer, outerMirror->id, 3.5f);

        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");

        const auto* loadedMember = loader.getGraphModel().getNodeDescriptor (member);
        expect (loadedMember != nullptr && ! loadedMember->params.empty());
        if (loadedMember == nullptr || loadedMember->params.empty())
            return;

        expectEquals (loadedMember->params[0].defaultValue, 3.5f,
                     "the real member's own Gain value, set two redirect hops away via the OUTER group's mirror, "
                     "must still survive a reload - the same live-processor-restore hazard as the single-level "
                     "case, just with one more level of mirroring for a persistence fix to accidentally miss");
    }

    void runLoadClearsUndoHistoryTest()
    {
        TempProjectFile tempFile;

        ProjectController saver;
        saver.addNode (NodeKind::Gain, { 1.0f, 2.0f });
        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

    // Pre-load edits must not stay undoable after loading.
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, { 3.0f, 4.0f });
        controller.setParam (gain, 1, -6.0f);
        expect (controller.canUndo());

        expect (controller.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");
        expect (! controller.canUndo(), "a just-opened project has nothing to undo");
        expect (! controller.canRedo(), "a just-opened project has nothing to redo");
        expect (! controller.isDirty());
    }

    void runDirtyTrackingTest()
    {
        TempProjectFile tempFile;

        ProjectController controller;
        expect (controller.getCurrentProjectFile() == juce::File{},
               "a brand new ProjectController has no current project file yet");
        expect (! controller.isDirty(), "the constructor's own initial default Output/Mixer setup should not count as unsaved work");

        const auto gain = controller.addNode (NodeKind::Gain, { 1.0f, 2.0f });
        expect (controller.isDirty(), "adding a node is a real mutation - should mark the project dirty");

        expect (controller.saveProjectToFile (tempFile.file), "save should succeed");
        expect (controller.getCurrentProjectFile() == tempFile.file,
               "getCurrentProjectFile should report the file just saved to");
        expect (! controller.isDirty(), "saving should clear the dirty flag");

        controller.setParam (gain, 1, 0.3f);
        expect (controller.isDirty(), "a further mutation after a save should mark the project dirty again");

        // Previews must not trigger a save.
        expect (controller.saveProjectToFile (tempFile.file));
        expect (! controller.isDirty());
        controller.previewParam (gain, 1, 0.6f);
        expect (! controller.isDirty(), "previewParam (live-audio-only, no undo transaction) must not mark the project dirty");

        // Loading counts as clean and sets the file.
        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");
        expect (loader.getCurrentProjectFile() == tempFile.file,
               "getCurrentProjectFile should report the file just loaded from");
        expect (! loader.isDirty(), "a freshly loaded project should not read as dirty");

        loader.moveNode (gain, { 9.0f, 9.0f });
        expect (loader.isDirty(), "a mutation after load should mark the project dirty");
    }

    // autosaveToFile() must not block on the write.
    // It must recapture only plugins that could differ.
    // `touched` gets setParam: captured.
    // `untouched` changes raw, no editor: skipped.
    // `editorNode` changes raw, editor open: captured.
    void runAutosaveIncrementalCaptureTest()
    {
        TempProjectFile tempFile;
        ProjectController controller;

        const auto touchedResult = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, { 10.0f, 10.0f });
        const auto untouchedResult = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, { 40.0f, 40.0f });
        const auto editorResult = controller.loadPlugin (testPluginPath(), testSampleRate, testBlockSize, { 70.0f, 70.0f });
        expect (touchedResult.id != invalidNodeId && untouchedResult.id != invalidNodeId && editorResult.id != invalidNodeId,
               "all three fixture plugin instances should load");
        if (touchedResult.id == invalidNodeId || untouchedResult.id == invalidNodeId || editorResult.id == invalidNodeId)
            return;

        expect (! touchedResult.descriptor.params.empty() && ! untouchedResult.descriptor.params.empty()
                && ! editorResult.descriptor.params.empty());
        if (touchedResult.descriptor.params.empty() || untouchedResult.descriptor.params.empty()
            || editorResult.descriptor.params.empty())
            return;

        const auto touchedParamId = touchedResult.descriptor.params[0].id;
        const auto untouchedParamId = untouchedResult.descriptor.params[0].id;
        const auto editorParamId = editorResult.descriptor.params[0].id;

        // Non-default seeds, so checks can't pass by accident.
        controller.setParam (touchedResult.id, touchedParamId, 0.1f);
        controller.setParam (untouchedResult.id, untouchedParamId, 0.2f);
        controller.setParam (editorResult.id, editorParamId, 0.3f);

        auto waitForWrite = [&] (juce::int64 previousSize) -> bool
        {
            for (int i = 0; i < 300; ++i)
            {
                if (tempFile.file.getSize() != previousSize)
                    return true;
                juce::Thread::sleep (10);
            }
            return false;
        };

        // First autosave captures all three, being new.
        controller.autosaveToFile (tempFile.file);
        expect (waitForWrite (0), "the background autosave write should land on disk within the timeout");
        expect (! controller.isDirty(), "a successful autosave should clear isDirty");
        const auto sizeAfterFirstSave = tempFile.file.getSize();

        // `untouched` and `editorNode` change on the processor.
        // Like a plugin GUI. Only the latter's editor opens.
        controller.setParam (touchedResult.id, touchedParamId, 0.55f);

        auto* untouchedLive = controller.getGraphModel().getLiveProcessor (untouchedResult.id);
        auto* editorLive = controller.getGraphModel().getLiveProcessor (editorResult.id);
        expect (untouchedLive != nullptr && editorLive != nullptr);
        if (untouchedLive == nullptr || editorLive == nullptr)
            return;

        untouchedLive->getParameters().getUnchecked (static_cast<int> (untouchedParamId))->setValueNotifyingHost (0.65f);
        editorLive->getParameters().getUnchecked (static_cast<int> (editorParamId))->setValueNotifyingHost (0.75f);

        expect (controller.showPluginGui (editorResult.id), "the fixture has a real editor and should open");

        controller.autosaveToFile (tempFile.file);
        expect (waitForWrite (sizeAfterFirstSave), "the second autosave's background write should also land");

        controller.hidePluginGui (editorResult.id);

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "reload should succeed");

        auto liveValueOf = [&] (ProjectController& c, NodeId id, uint32_t paramId) -> float
        {
            auto* live = c.getGraphModel().getLiveProcessor (id);
            return live == nullptr ? -1.0f : live->getParameters().getUnchecked (static_cast<int> (paramId))->getValue();
        };

        expectWithinAbsoluteError (liveValueOf (loader, touchedResult.id, touchedParamId), 0.55f, 1.0e-3f,
                                   "a node touched via setParam between autosaves should be recaptured with its latest value");
        expectWithinAbsoluteError (liveValueOf (loader, untouchedResult.id, untouchedParamId), 0.2f, 1.0e-3f,
                                   "a node never touched via the tree and never GUI-opened should keep its FIRST-save "
                                   "value - the direct 0.65 change made straight on its live processor must be skipped");
        expectWithinAbsoluteError (liveValueOf (loader, editorResult.id, editorParamId), 0.75f, 1.0e-3f,
                                   "a node with its native editor open must always be recaptured, even with no "
                                   "tree-tracked edit at all - the safety net for non-exposed/GUI-only state changes");
    }

    // Exercises persist/loadPersistedMidiMappings() via a real file.
    void runMidiMappingsPersistRoundTripTest()
    {
        TempProjectFile tempFile;

        ProjectController saver;
        const auto gain = saver.addNode (NodeKind::Gain, { 1.0f, 1.0f });

        MidiMapping mapping;
        mapping.id = 5;
        mapping.deviceIdentifier = "device-a";
        mapping.channel = 3;
        mapping.messageType = MidiMappingMessageType::controllerChange;
        mapping.number = 74;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;
        mapping.amount = 0.6f;
        mapping.unipolar = true;
        mapping.takeoverMode = MidiTakeoverMode::scale;
        mapping.relative = true;
        mapping.relativeAccumulated = 0.9f;   // off-center, see non-persistence check below.
        mapping.momentary = true;

        saver.persistMidiMappings ({ mapping });
        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");

        const auto loaded = loader.loadPersistedMidiMappings();
        expectEquals ((int) loaded.size(), 1, "exactly one mapping should survive the round trip");
        if (loaded.size() != 1)
            return;

        const auto& m = loaded[0];
        expectEquals ((int) m.id, 5, "mapping id should round-trip exactly");
        expectEquals (m.deviceIdentifier, juce::String ("device-a"), "device identifier should round-trip exactly");
        expectEquals (m.channel, 3, "channel should round-trip exactly");
        expect (m.messageType == MidiMappingMessageType::controllerChange, "messageType should round-trip exactly");
        expectEquals (m.number, 74, "controller number should round-trip exactly");
        expectEquals ((int) m.targetNodeId, (int) gain, "target node id should round-trip exactly");
        expectEquals ((int) m.targetParamId, 1, "target param id should round-trip exactly");
        expectWithinAbsoluteError (m.amount, 0.6f, 1.0e-6f, "amount should round-trip exactly");
        expect (m.unipolar, "unipolar should round-trip exactly");
        expect (m.takeoverMode == MidiTakeoverMode::scale, "takeoverMode should round-trip exactly (M-MIDI.9)");
        expect (m.relative, "relative should round-trip exactly (M-MIDI.9)");
        expectWithinAbsoluteError (m.relativeAccumulated, 0.5f, 1.0e-6f,
                                    "relativeAccumulated is runtime-only - a freshly loaded mapping should come back centered, "
                                    "not whatever the saver's own copy happened to hold");
        expect (m.momentary, "momentary should round-trip exactly (M-MIDI.10)");
    }

    void runPresetRoundTripGainTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto gain = controller.addNode (NodeKind::Gain, { 5.0f, 6.0f });
        controller.setParam (gain, 1, 0.33f);   // deliberately non-default.
        expect (controller.renameNode (gain, "My Gain"), "renaming the source node should succeed");

        const auto saveResult = controller.saveNodeAsPreset (gain, presetsRoot.dir);
        expect (saveResult.ok, "saving a Gain node as a preset should succeed: " + saveResult.error);
        if (! saveResult.ok)
            return;
        expectEquals (saveResult.name, juce::String ("My Gain"), "a renamed node's preset should be named after its current node name, not the generic \"Preset\" sequence");

        const auto newId = controller.createNodeFromPreset (juce::File (saveResult.path), { 40.0f, 41.0f },
                                                             invalidNodeId, testSampleRate, testBlockSize);
        expect (newId != invalidNodeId, "creating a node from the preset should succeed");
        if (newId == invalidNodeId)
            return;

        const auto* desc = controller.getGraphModel().getNodeDescriptor (newId);
        expect (desc != nullptr);
        if (desc == nullptr)
            return;

        expect (desc->kind == NodeKind::Gain, "the new node should be the same kind as the preset's source");
        expect (desc->name == "My Gain", "the new node should inherit the source node's label");

        const auto paramIt = std::find_if (desc->params.begin(), desc->params.end(),
                                            [] (const ParamDescriptor& p) { return p.id == 1; });
        expect (paramIt != desc->params.end());
        if (paramIt != desc->params.end())
            expectWithinAbsoluteError (paramIt->defaultValue, 0.33f, 1.0e-4f,
                                       "the new node's param value should match the preset's captured value, "
                                       "not Gain's own 0.8 default");

        expect (controller.canUndo());
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (newId), "a single undo() should remove the whole preset-created node");
    }

    void runPresetRoundTripPluginStateTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto pluginResult = controller.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 50.0f, 60.0f });
        expect (pluginResult.id != invalidNodeId, "fixture plugin should load: " + pluginResult.error);
        if (pluginResult.id == invalidNodeId)
            return;

        expect (! pluginResult.descriptor.params.empty());
        if (pluginResult.descriptor.params.empty())
            return;

        const auto levelParamId = pluginResult.descriptor.params[0].id;

        auto* liveSource = controller.getGraphModel().getLiveProcessor (pluginResult.id);
        expect (liveSource != nullptr);
        if (liveSource == nullptr)
            return;

        liveSource->prepareToPlay (testSampleRate, testBlockSize);
        liveSource->getParameters().getUnchecked (static_cast<int> (levelParamId))->setValueNotifyingHost (0.15f);

        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveSource->processBlock (pushBuffer, midi);
        }

        const auto saveResult = controller.saveNodeAsPreset (pluginResult.id, presetsRoot.dir);
        expect (saveResult.ok, "saving a plugin node as a preset should succeed: " + saveResult.error);
        if (! saveResult.ok)
            return;

        const auto newId = controller.createNodeFromPreset (juce::File (saveResult.path), { 20.0f, 0.0f },
                                                             invalidNodeId, testSampleRate, testBlockSize);
        expect (newId != invalidNodeId, "creating a node from the plugin preset should succeed");
        if (newId == invalidNodeId)
            return;

        auto* liveCopy = controller.getGraphModel().getLiveProcessor (newId);
        expect (liveCopy != nullptr, "the preset-created node should have its own live processor");
        if (liveCopy == nullptr)
            return;

        const auto copyHostValue = liveCopy->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue();
        expectWithinAbsoluteError (copyHostValue, 0.15f, 1.0e-3f,
                                   "the preset-created node's param value should match the captured value, "
                                   "not the plugin's 0.5 default");

        // DSP proof.
        liveCopy->prepareToPlay (testSampleRate, testBlockSize);
        juce::AudioBuffer<float> buffer (2, 256);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            buffer.setSample (0, i, 1.0f);
            buffer.setSample (1, i, 1.0f);
        }
        juce::MidiBuffer midi;
        liveCopy->processBlock (buffer, midi);

        expectWithinAbsoluteError (buffer.getSample (0, 0), 0.15f, 1.0e-2f,
                                   "the preset-created node's DSP should apply the captured 0.15 gain, "
                                   "not the plugin's 0.5 default");

        liveCopy->releaseResources();
        liveSource->releaseResources();
    }

    void runAddNodeWithDefaultPresetTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto paramValue = [&controller] (NodeId id)
        {
            const auto* d = controller.getGraphModel().getNodeDescriptor (id);
            if (d == nullptr)
                return -1.0f;
            const auto it = std::find_if (d->params.begin(), d->params.end(),
                                          [] (const ParamDescriptor& p) { return p.id == 1; });
            return it != d->params.end() ? it->defaultValue : -1.0f;
        };

        // No "default" preset yet: behaves like addNode().
        const auto plain = controller.addNodeWithDefaultPreset (NodeKind::Gain, { 0.0f, 0.0f }, invalidNodeId,
                                                                testSampleRate, testBlockSize, presetsRoot.dir);
        expect (plain != invalidNodeId, "adding a node with no default preset should still succeed");
        expectWithinAbsoluteError (paramValue (plain), 0.0f, 1.0e-4f,
                                   "with no default preset the node has Gain's own built-in default");

        // Save a non-default value as the kind's "default" preset.
        controller.setParam (plain, 1, 0.42f);
        const auto saved = controller.saveNodeAsPreset (plain, presetsRoot.dir, "default");
        expect (saved.ok, "saving the default preset should succeed: " + saved.error);

        // A fresh same-kind add now uses that preset.
        const auto fromDefault = controller.addNodeWithDefaultPreset (NodeKind::Gain, { 40.0f, 40.0f }, invalidNodeId,
                                                                      testSampleRate, testBlockSize, presetsRoot.dir);
        expect (fromDefault != invalidNodeId && fromDefault != plain, "the new node should be a distinct node");
        expectWithinAbsoluteError (paramValue (fromDefault), 0.42f, 1.0e-4f,
                                   "a fresh node of this kind now loads the saved 'default' preset, not the 0.8 built-in");

        expect (controller.canUndo());
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (fromDefault),
                "one undo removes the whole default-preset-created node");

        // Kinds without a default preset are untouched.
        const auto pan = controller.addNodeWithDefaultPreset (NodeKind::Pan, { 80.0f, 80.0f }, invalidNodeId,
                                                              testSampleRate, testBlockSize, presetsRoot.dir);
        expect (pan != invalidNodeId, "an unrelated kind with no default preset still adds fine");
        expect (controller.getGraphModel().getNodeDescriptor (pan) != nullptr
                    && controller.getGraphModel().getNodeDescriptor (pan)->kind == NodeKind::Pan,
                "and it is the plain kind, not something from another kind's preset");
    }

    void runGroupPresetRoundTripFlatTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto memberA = controller.addNode (NodeKind::Gain, { 10.0f, 20.0f });
        const auto memberB = controller.addNode (NodeKind::Pan, { 110.0f, 20.0f });
        controller.setParam (memberA, 1, 0.33f);   // deliberately non-default.

        const auto groupId = controller.createGroup ({ memberA, memberB }, "Flat Group");
        expect (groupId != invalidNodeId, "creating the source group should succeed");
        if (groupId == invalidNodeId)
            return;

        const auto internalEdge = controller.connectEdge (memberA, 2, memberB, 1);   // memberA Audio Out -> memberB Audio In
        expect (internalEdge != invalidEdgeId, "the internal edge between the two members should connect");

        const auto exposedMirror = controller.setGroupParamExposed (memberB, 1, true);
        expect (exposedMirror.has_value(), "exposing memberB's param onto the group should succeed");

        const auto saveResult = controller.saveGroupAsPreset (groupId, presetsRoot.dir);
        expect (saveResult.ok, "saving the group as a preset should succeed: " + saveResult.error);
        if (! saveResult.ok)
            return;
        expectEquals (saveResult.name, juce::String ("Flat Group"), "a named group's preset should be named after the group's current name, not the generic \"Preset\" sequence");

        const auto newGroupId = controller.createGroupFromPreset (juce::File (saveResult.path), { 500.0f, 500.0f },
                                                                   invalidNodeId, testSampleRate, testBlockSize);
        expect (newGroupId != invalidNodeId, "restoring the group preset should succeed");
        if (newGroupId == invalidNodeId)
            return;
        expect (newGroupId != groupId, "the restored group should have a brand-new id, not the original's");

        const auto* newGroupDesc = controller.getGraphModel().getNodeDescriptor (newGroupId);
        expect (newGroupDesc != nullptr && newGroupDesc->kind == NodeKind::Group);
        if (newGroupDesc == nullptr)
            return;
        expectEquals (newGroupDesc->name, juce::String ("Flat Group"), "the restored group's name should match the captured one");
        expectEquals (newGroupDesc->canvasPosition.x, 500.0f, "the restored group should land at the given drop position");
        expectEquals (newGroupDesc->canvasPosition.y, 500.0f, "the restored group should land at the given drop position");
        expectEquals (newGroupDesc->parentGroupId, static_cast<NodeId> (invalidNodeId),
                     "with no parentGroupId argument, the restore should land at the project root");

        NodeId newMemberA = invalidNodeId, newMemberB = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != newGroupId)
                continue;
            if (desc.kind == NodeKind::Gain) newMemberA = id;
            if (desc.kind == NodeKind::Pan) newMemberB = id;
        }
        expect (newMemberA != invalidNodeId && newMemberB != invalidNodeId, "both members should be restored under the new group");
        if (newMemberA == invalidNodeId || newMemberB == invalidNodeId)
            return;
        expect (newMemberA != memberA && newMemberB != memberB, "the restored members should have brand-new ids too");

        // Relative layout survives the translation.
        const auto* newADesc = controller.getGraphModel().getNodeDescriptor (newMemberA);
        const auto* newBDesc = controller.getGraphModel().getNodeDescriptor (newMemberB);
        expectWithinAbsoluteError (newBDesc->canvasPosition.x - newADesc->canvasPosition.x, 100.0f, 1.0e-3f,
                                   "relative layout between captured nodes should be preserved by the restore's "
                                   "single translation delta");

        const auto paramIt = std::find_if (newADesc->params.begin(), newADesc->params.end(),
                                            [] (const ParamDescriptor& p) { return p.id == 1; });
        expect (paramIt != newADesc->params.end());
        if (paramIt != newADesc->params.end())
            expectWithinAbsoluteError (paramIt->defaultValue, 0.33f, 1.0e-4f,
                                       "the restored member's param value should match the captured one");

        bool foundInternalEdge = false;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
            if (edge.fromNode == newMemberA && edge.toNode == newMemberB)
                foundInternalEdge = true;
        expect (foundInternalEdge, "the internal edge between the two members should reconnect between the new ids");

        expect (! newGroupDesc->params.empty(), "the exposed-param mirror should be restored on the new group");
        if (! newGroupDesc->params.empty())
            expect (newGroupDesc->params[0].groupExposedFromNode.has_value()
                    && *newGroupDesc->params[0].groupExposedFromNode == newMemberB,
                   "the restored exposed-param mirror should point at the NEW member's id, not the original captured one");

        expect (controller.canUndo(), "the whole restore should be one undo step");
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (newGroupId),
               "a single undo() should remove the whole restored group (every node and edge it created)");
    }

    void runGroupPresetRoundTripNestedTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto memberC = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto innerGroup = controller.createGroup ({ memberC }, "Inner");
        expect (controller.setGroupParamExposed (memberC, 1, true).has_value(),
               "exposing memberC's param onto the inner group should succeed");

        const auto outerGroup = controller.createGroup ({ innerGroup }, "Outer");
        expect (outerGroup != invalidNodeId);
        if (outerGroup == invalidNodeId)
            return;

        const auto saveResult = controller.saveGroupAsPreset (outerGroup, presetsRoot.dir);
        expect (saveResult.ok, "saving the outer (nested) group as a preset should succeed: " + saveResult.error);
        if (! saveResult.ok)
            return;

        const auto newOuterId = controller.createGroupFromPreset (juce::File (saveResult.path), { 300.0f, 0.0f },
                                                                   invalidNodeId, testSampleRate, testBlockSize);
        expect (newOuterId != invalidNodeId, "restoring the nested group preset should succeed");
        if (newOuterId == invalidNodeId)
            return;

        NodeId newInnerGroup = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == newOuterId && desc.kind == NodeKind::Group)
                newInnerGroup = id;
        expect (newInnerGroup != invalidNodeId, "the nested inner group should be restored under the new outer group - "
                                                "confirms recursive capture");
        if (newInnerGroup == invalidNodeId)
            return;

        NodeId newMemberC = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == newInnerGroup && desc.kind == NodeKind::Gain)
                newMemberC = id;
        expect (newMemberC != invalidNodeId, "the innermost member should be restored under the new inner group");
        if (newMemberC == invalidNodeId)
            return;

        const auto* newInnerDesc = controller.getGraphModel().getNodeDescriptor (newInnerGroup);
        expect (newInnerDesc != nullptr && ! newInnerDesc->params.empty(),
               "the inner group's own exposed-param mirror should be restored");
        if (newInnerDesc == nullptr || newInnerDesc->params.empty())
            return;

        expect (newInnerDesc->params[0].groupExposedFromNode.has_value()
                && *newInnerDesc->params[0].groupExposedFromNode == newMemberC,
               "the nested group's own exposed-param mirror should remap to point at the NEW innermost member's "
               "id, not the original captured one - confirms recursive capture remaps exposure at any depth");
    }

    void runGroupPresetExcludesExternalStateTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto external = controller.addNode (NodeKind::Gain, {});
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");
        expect (groupId != invalidNodeId);
        if (groupId == invalidNodeId)
            return;

        // A crossing edge must never be saved.
        const auto externalEdge = controller.connectEdge (member, 2, external, 1);
        expect (externalEdge != invalidEdgeId, "the external edge should connect before saving");

        // MIDI mappings are never captured either.
        MidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = member;
        mapping.targetParamId = 1;
        controller.persistMidiMappings ({ mapping });

        const auto saveResult = controller.saveGroupAsPreset (groupId, presetsRoot.dir);
        expect (saveResult.ok, "saving should succeed despite the external edge/mapping: " + saveResult.error);
        if (! saveResult.ok)
            return;

        auto root = juce::ValueTree::fromXml (juce::File (saveResult.path).loadFileAsString());
        expect (root.isValid());
        int edgeChildCount = 0;
        for (const auto child : root)
            if (child.hasType ("Edge"))
                ++edgeChildCount;
        expectEquals (edgeChildCount, 0, "the external edge must not appear in the saved group preset file at all");

        const auto newGroupId = controller.createGroupFromPreset (juce::File (saveResult.path), { 400.0f, 0.0f },
                                                                   invalidNodeId, testSampleRate, testBlockSize);
        expect (newGroupId != invalidNodeId, "restoring should still succeed with no external edge/mapping to carry over");
        if (newGroupId == invalidNodeId)
            return;

        NodeId newMember = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == newGroupId && desc.kind == NodeKind::Gain)
                newMember = id;
        expect (newMember != invalidNodeId);
        if (newMember == invalidNodeId)
            return;

        bool hasAnyEdge = false;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
            if (edge.fromNode == newMember || edge.toNode == newMember)
                hasAnyEdge = true;
        expect (! hasAnyEdge, "the restored member should have no edges at all - the excluded external edge must "
                              "never resurrect as a dangling reference, and nothing here should have crashed");
    }

    void runGroupPresetRestoreIdsDontCollideTest()
    {
        TempPresetsRoot presetsRoot;
        ProjectController controller;

        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");
        const auto saveResult = controller.saveGroupAsPreset (groupId, presetsRoot.dir);
        expect (saveResult.ok, "saving should succeed: " + saveResult.error);
        if (! saveResult.ok)
            return;

        // Restore twice: reused ids would clobber nodes.
        const auto firstRestoreId = controller.createGroupFromPreset (juce::File (saveResult.path), { 0.0f, 0.0f },
                                                                       invalidNodeId, testSampleRate, testBlockSize);
        const auto secondRestoreId = controller.createGroupFromPreset (juce::File (saveResult.path), { 500.0f, 0.0f },
                                                                        invalidNodeId, testSampleRate, testBlockSize);
        expect (firstRestoreId != invalidNodeId && secondRestoreId != invalidNodeId);
        if (firstRestoreId == invalidNodeId || secondRestoreId == invalidNodeId)
            return;
        expect (firstRestoreId != secondRestoreId, "two restores of the same preset file must mint two different ids");

        std::vector<NodeId> firstMembers, secondMembers;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId == firstRestoreId) firstMembers.push_back (id);
            if (desc.parentGroupId == secondRestoreId) secondMembers.push_back (id);
        }
        expect (! firstMembers.empty() && ! secondMembers.empty());
        for (const auto id : firstMembers)
            expect (std::find (secondMembers.begin(), secondMembers.end(), id) == secondMembers.end(),
                   "the two restores' own member ids must never overlap - each restore always mints strictly new ids");

        expect (controller.getGraphModel().containsNode (groupId)
                && controller.getGraphModel().containsNode (firstRestoreId)
                && controller.getGraphModel().containsNode (secondRestoreId),
               "the original group and both restores should all coexist without any id collision");
    }

    // A duplicated Sampler once got two <Node> children:
    // loadSample() appends one before the mirror pass.
    // It surfaced only on reopening.
    void runDuplicateSamplerLeavesOneTreeNodeTest()
    {
        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.5f, testSampleRate);

        ProjectController controller;
        const auto sampler = controller.addNode (NodeKind::Sampler, {});
        expect (controller.loadSample (sampler, wav.file),
                "loading the fixture WAV should succeed: " + controller.getLastSampleError());

        const auto copy = controller.duplicateNode (sampler, { 24.0f, 24.0f }, testSampleRate, testBlockSize);
        expect (copy != invalidNodeId, "duplicating a Sampler node should succeed");
        if (copy == invalidNodeId)
            return;

        const auto xml = controller.dumpProjectXml();
        expectEquals (countNodeChildrenWithId (xml, sampler), 1, "the source Sampler should appear exactly once in the tree");
        expectEquals (countNodeChildrenWithId (xml, copy), 1, "the duplicate should appear exactly ONCE in the tree");

        // The survivor must be the FINAL descriptor.
        auto doc = juce::XmlDocument::parse (xml);
        expect (doc != nullptr);
        if (doc == nullptr)
            return;

        for (auto* child : doc->getChildIterator())
            if (child->hasTagName ("Node") && (NodeId) child->getIntAttribute ("id") == (int) copy)
                expectWithinAbsoluteError ((float) child->getDoubleAttribute ("x"), 24.0f, 1.0e-3f,
                                           "the surviving child should be the offset duplicate, not a stale pre-offset mirror");
    }

    // Duplicate ids in a file must not crash.
    // addNode() rejects reused ids by DESTROYING the processor.
    // That once left a dangling pointer.
    void runDuplicateNodeIdInFileLoadsCleanlyTest()
    {
        TempProjectFile tempFile;
        NodeId savedGainId = invalidNodeId;

        {
            ProjectController saver;
            const auto gain = saver.addNode (NodeKind::Gain, { 5.0f, 6.0f });
            savedGainId = gain;
            saver.setParam (gain, 1, 0.25f);
            expect (saver.saveProjectToFile (tempFile.file), "saving should succeed");

            // Corrupt like the bug: a stale duplicate first.
            auto doc = juce::XmlDocument::parse (tempFile.file);
            expect (doc != nullptr, "the saved file should parse");
            if (doc == nullptr)
                return;

            juce::XmlElement* live = nullptr;
            for (auto* child : doc->getChildIterator())
                if (child->hasTagName ("Node") && (NodeId) child->getIntAttribute ("id") == (int) gain)
                    live = child;

            expect (live != nullptr, "the saved file should contain the Gain node");
            if (live == nullptr)
                return;

            auto* stale = new juce::XmlElement (*live);
            stale->setAttribute ("x", 999.0);
            doc->prependChildElement (stale);
            expect (tempFile.file.replaceWithText (doc->toString()), "rewriting the corrupted file should succeed");
        }

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize),
                "a project with a duplicated node id should still load");

        int gainNodes = 0;
        for (const auto& [id, desc] : loader.getGraphModel().getAllNodes())
            if (desc.kind == NodeKind::Gain)
                ++gainNodes;

        expectEquals (gainNodes, 1, "the duplicated id should restore as exactly one live node");

        const auto* desc = loader.getGraphModel().getNodeDescriptor (savedGainId);
        expect (desc != nullptr, "the restored Gain node should keep its saved id");
        if (desc == nullptr)
            return;

        // The LAST child wins, as in rebuildIndices().
        expectWithinAbsoluteError (desc->canvasPosition.x, 5.0f, 1.0e-3f,
                                   "the live (last) child should win over the stale prepended one");

        // And it must have a live processor.
        expect (loader.getGraphModel().getLiveProcessor (savedGainId) != nullptr,
                "the restored node should have a live processor");

        // Re-saving must emit a repaired file.
        expectEquals (countNodeChildrenWithId (loader.dumpProjectXml(), savedGainId), 1,
                      "a re-save of the repaired project should carry exactly one child for that id");
    }
};

static ProjectPersistenceTests projectPersistenceTests;

} // namespace loom
