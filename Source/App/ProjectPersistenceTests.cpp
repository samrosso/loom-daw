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

    // Set by CMakeLists.txt from the LoomClapTestPlugin target - see
    // ClapHostingTests.cpp, which already established this same pattern.
    // Reused here (rather than the VST3 fixture) because ClapPluginFormat.cpp
    // is this project's own state-persistence code (JUCE's VST3PluginFormat
    // is built-in, already production-grade) - a real save/load round trip
    // through it is the stronger proof for M8.
    juce::String testClapPluginPath() { return LOOM_CLAP_TEST_PLUGIN_PATH; }

    // The VST3 fixture instead, for runAutosaveIncrementalCaptureTest():
    // that test needs a real editor window (LoomTestPlugin has one, see its
    // own class comment; LoomClapTestPlugin doesn't) and synchronous
    // setValueNotifyingHost-updates-getStateInformation behavior (no
    // processBlock push needed to commit a value, unlike the CLAP fixture's
    // event-queue model — see LoomTestPluginProcessor.cpp's plain
    // level->get()/setValueNotifyingHost()).
    juce::String testPluginPath() { return LOOM_TEST_PLUGIN_VST3_PATH; }

    // Deletes its file on scope exit regardless of how the test returns -
    // every early-return branch below (a failed load/save assertion) would
    // otherwise leak a temp file.
    struct TempProjectFile
    {
        juce::File file { juce::File::createTempFile (".loomproj") };
        ~TempProjectFile() { file.deleteFile(); }
    };

    // Node presets: saveNodeAsPreset()'s presetsRoot parameter exists
    // entirely so tests can redirect away from the real per-machine
    // PresetListing::presetsRootFolder() - same hazard TempProjectFile
    // above (and AppSettings' own customSettingsFile constructor overload)
    // exist to avoid, see saveNodeAsPreset's own doc comment.
    struct TempPresetsRoot
    {
        juce::File dir { juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoomPresetTest_" + juce::String (juce::Random::getSystemRandom().nextInt64())) };
        ~TempPresetsRoot() { dir.deleteRecursively(); }
    };

    // Deletes its file on scope exit, same reasoning as TempProjectFile.
    struct TempWavFile
    {
        juce::File file { juce::File::createTempFile (".wav") };
        ~TempWavFile() { file.deleteFile(); }
    };

    // A short constant-level mono WAV - the minimum loadSample() accepts.
    // Mirrors ProjectControllerTests.cpp's own writeConstantWavFile;
    // duplicated rather than shared because that one is a private member of
    // a different UnitTest class.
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

    // How many <Node> children of the project root carry `id`. Anything but
    // 1 for a live node id means the tree is corrupt - see
    // runDuplicateSamplerLeavesOneTreeNodeTest below.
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
    M8 (§7) - the milestone's actual acceptance test: "save a project with at
    least one native node and one loaded plugin at a non-default parameter
    value, quit, relaunch, load - the graph, connections, and plugin
    parameter values are identical to before quitting."

    "Quit, relaunch" is modelled as two entirely separate ProjectController
    instances - not just a variable going out of scope, a fresh object with
    its own GraphModel/ProjectState/PluginHost/nextNodeId counter - talking
    to each other only through a real file on disk. That's the strongest
    proxy for "actually quit and relaunched" a unit test can offer short of
    literally spawning a second process, and it's the same discipline §2.3
    already asks of the graph engine itself ("manual listening is not a
    CI-safe correctness test").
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
        saver.setParam (gain, 1, juce::Decibels::gainToDecibels (0.25f));   // Gain's default is 0 dB (see buildDescriptor) - deliberately non-default
        saver.setTempo (140.0);            // M10 - default is 120 (see TransportState.h), deliberately non-default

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

        // Pushes the CLAP_EVENT_PARAM_VALUE that actually applies the new
        // value inside the plugin's own DSP (see ClapPluginInstance::
        // processBlock's comment - setValueNotifyingHost() alone only
        // updates the host-side cache). getStateInformation(), called from
        // saveProjectToFile() below, reads the plugin's own internal state
        // (LoomClapTestPlugin's `level` field) - without this call it would
        // still be the 0.5 construction-time default, not 0.1.
        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveProcessor->processBlock (pushBuffer, midi);
        }

        const auto edge = saver.connectEdge (gain, 2, pluginResult.id, 1);
        expect (edge != invalidEdgeId, "gain -> plugin edge should connect");

        expect (saver.saveProjectToFile (tempFile.file), "save should succeed");

        // --- "Quit, relaunch, load" - an entirely separate instance ---
        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");

        // M10: tempo lives on the tree root, not on any node - loadProjectFromFile's
        // ProjectState::loadInto() call doesn't touch it (it only rebuilds nodes/
        // edges), so this also exercises the explicit resync line right after it.
        expectWithinAbsoluteError (loader.getTempo(), 140.0, 1.0e-6,
                                   "the project's non-default tempo should survive the round trip");

        // 4, not 2: saver's constructor already added a default Output node
        // (id 1) and a default Mixer node (id 2, pre-wired into Output - see
        // ProjectController's own comment) alongside the Gain and plugin this
        // test explicitly added, and saveProjectToFile persists every node in
        // the graph, not just the ones this test created. Likewise the edge
        // count includes the default Mixer->Output edge alongside the test's
        // own gain->plugin edge.
        const auto& loadedNodes = loader.getGraphModel().getAllNodes();
        expectEquals (loadedNodes.size(), (size_t) 4, "all four nodes (default Output + default Mixer + Gain + plugin) should be restored");
        expectEquals (loader.getGraphModel().getAllEdges().size(), (size_t) 2, "both edges (default Mixer->Output + gain->plugin) should be restored");

        const auto* loadedGainDesc = loader.getGraphModel().getNodeDescriptor (gain);
        expect (loadedGainDesc != nullptr, "the gain node should be restored under its original id");
        if (loadedGainDesc != nullptr)
            expectWithinAbsoluteError (loadedGainDesc->params[0].defaultValue, juce::Decibels::gainToDecibels (0.25f), 1.0e-5f,
                                       "the native node's non-default param value should survive the round trip");

        // M10 regression test: GraphModel::addLiveNode now pushes the
        // restored descriptor value into a freshly-built native processor
        // (see its own comment). Before that fix, the check just above
        // (the *descriptor* value) already passed, but the reloaded node's
        // *live DSP* silently kept GainProcessor's hardcoded unity constructor
        // default instead - this is what actually caught that.
        auto* reloadedGainProcessor = loader.getGraphModel().getLiveProcessor (gain);
        expect (reloadedGainProcessor != nullptr, "the gain node should have a live processor again after load");
        if (reloadedGainProcessor != nullptr)
        {
            reloadedGainProcessor->prepareToPlay (testSampleRate, testBlockSize);
            juce::AudioBuffer<float> gainBuffer (2, 256);
            juce::MidiBuffer gainMidi;

            // GainProcessor smooths over ~20ms from whatever value it was
            // constructed with (1.0) toward the just-restored target (0.25)
            // - render enough blocks for it to settle, matching
            // NodeProcessorTests.cpp's runSettled() precedent. Refilled
            // every block, unlike the single-shot plugin check below: this
            // calls GainProcessor::processBlock directly (no graph pulling
            // a constant source upstream), and it multiplies in place.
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

        // Host-side value: what ProjectController::syncPluginParams() and
        // the UI's macro knobs actually read. Proves ClapPluginInstance::
        // setStateInformation() resynced its ClapParameter cache from the
        // plugin's own clap.params::get_value(), not just the DSP - see its
        // own comment for why that's a separate concern from the render
        // check below.
        const auto reloadedValue = reloadedProcessor->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue();
        expectWithinAbsoluteError (reloadedValue, 0.1f, 1.0e-3f,
                                   "the reloaded plugin's own parameter value should read 0.1, not its 0.5 default");

        // DSP-level proof, same discipline as ClapHostingTests.cpp's audio
        // render check: render a block and confirm the *actual gain applied*
        // reflects the restored state, not just a descriptor field agreeing
        // with itself.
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

        // ProjectController's constructor already adds a default Output
        // node (id 1) and a default Mixer node (id 2) - see its own comment
        // - so these two Gain nodes get ids 3 and 4, not 1 and 2.
        ProjectController saver;
        saver.addNode (NodeKind::Gain, {});   // id 3
        saver.addNode (NodeKind::Gain, {});   // id 4
        expect (saver.saveProjectToFile (tempFile.file));

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize));

        const auto newId = loader.addNode (NodeKind::Gain, {});
        expect (newId == 5, "the next id after loading ids 1-4 must not collide with any of them");
    }

    // The duplicate-node acceptance test for PluginInstance nodes: a clone
    // must carry over the plugin's own internal DSP state (captured live via
    // getStateInformation(), see ProjectController::duplicateNode's own
    // comment), not just whatever's cached in the descriptor's params. Same
    // fixture/setup as runSaveLoadRoundTripTest() above - reused because that
    // test already establishes exactly how to push a value into this CLAP
    // fixture's *real* internal state (a bare setValueNotifyingHost() only
    // updates the host-side cache; the fixture's own `level` field only
    // updates once a processBlock() actually consumes the resulting
    // CLAP_EVENT_PARAM_VALUE event).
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

        // DSP-level proof, same discipline as runSaveLoadRoundTripTest(): the
        // duplicate must actually apply the cloned gain, not just agree with
        // itself at the descriptor level.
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

        // The clone must also be undoable as a single step, and the tree
        // mirror must carry the captured state along (not just the live
        // in-memory copy) - the earlier bug this guards against was the
        // duplicate sounding right immediately but reverting to the
        // plugin's default patch on the very next undo/redo.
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
        // Regression test: undo()/redo() resync the ENTIRE live graph from
        // the tree (GraphModel::clear() + reloadLivePluginNodes()), which
        // used to mean EVERY plugin node's live parameters visibly reset on
        // EVERY undo/redo step, not just the one node whose own edit is
        // actually being undone/redone. Two plugin nodes: A gets a
        // non-default live parameter value via an ordinary setParam() call
        // (never explicitly saved, so NodeDescriptor::pluginState for A stays
        // empty in the tree the whole time - the realistic common case, not
        // just the "already saved once" case runDuplicateClonesLivePluginStateTest
        // above covers). A completely separate, later undoable action (adding
        // node B) is then undone and redone - A must not be touched by either.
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

        // An ordinary, undoable parameter edit - NOT a save, so
        // pluginState never gets (re)populated in the tree for this node.
        controller.setParam (pluginA.id, levelParamId, 0.15f);
        expectWithinAbsoluteError (liveA->getParameters().getUnchecked (static_cast<int> (levelParamId))->getValue(),
                                   0.15f, 1.0e-3f, "setParam should apply immediately to the live plugin");

        // ClapParameter::setValue() only QUEUES the change - CLAP's own
        // spec-standard pattern delivers it to the plugin's real internal
        // state via a parameter-change event processed during the next
        // process() call, same precedent runDuplicateClonesLivePluginStateTest
        // above already established. Without this, getStateInformation()
        // below (via undo()'s own capture step) would read back the
        // plugin's stale/default internal state despite the host-side
        // AudioProcessorParameter already reporting 0.15.
        {
            juce::AudioBuffer<float> pushBuffer (2, 8);
            pushBuffer.clear();
            juce::MidiBuffer midi;
            liveA->processBlock (pushBuffer, midi);
        }

        // A second, unrelated undo step that has nothing to do with A.
        const auto pluginB = controller.loadPlugin (testClapPluginPath(), testSampleRate, testBlockSize, { 100.0f, 0.0f });
        expect (pluginB.id != invalidNodeId, "fixture plugin B should load: " + pluginB.error);
        if (pluginB.id == invalidNodeId)
            return;

        // Undo the load of B - A's own edit is two undo steps further back
        // and is not what's being undone here.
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

        // Redo B's load - A must still be untouched.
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

        // --- "Quit, relaunch, load" - an entirely separate instance ---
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

        // The outer group never had a port added on its own Input/Output -
        // confirms an otherwise-empty Group round-trips cleanly too, not
        // just the one with content.
        expect (loadedOuter->ports.empty(), "the outer group's own (never-populated) port list should stay empty");
    }

    // Same bug, one level deeper: the inner group's own mirror re-exposed
    // onto an outer group (setGroupParamExposed's own documented "re-expose
    // a mirror" case) - the outer knob is TWO redirect hops away from the
    // real member, so this catches a fix that only follows one hop.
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

        // Edits made before the load must not stay undoable after it: their
        // actions point at the replaced tree, so an undo would edit nothing
        // visible yet still use the step up and dirty the project.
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

        // previewParam deliberately never touches projectState (see its own
        // doc comment) - dragging a knob without releasing it must not
        // trigger a save.
        expect (controller.saveProjectToFile (tempFile.file));
        expect (! controller.isDirty());
        controller.previewParam (gain, 1, 0.6f);
        expect (! controller.isDirty(), "previewParam (live-audio-only, no undo transaction) must not mark the project dirty");

        // "Quit, relaunch, load" - loading should itself count as clean (a
        // just-opened project has no unsaved changes) and should update
        // getCurrentProjectFile to the newly loaded file.
        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, testSampleRate, testBlockSize), "load should succeed");
        expect (loader.getCurrentProjectFile() == tempFile.file,
               "getCurrentProjectFile should report the file just loaded from");
        expect (! loader.isDirty(), "a freshly loaded project should not read as dirty");

        loader.moveNode (gain, { 9.0f, 9.0f });
        expect (loader.isDirty(), "a mutation after load should mark the project dirty");
    }

    // UI-freeze fix: autosaveToFile() must (a) not block the caller on the
    // actual disk write, and (b) only re-capture getStateInformation() for a
    // plugin node that could plausibly have a different result than what's
    // already in the tree - either because it was touched via the tree
    // itself (setParam et al.) or because its own native editor window is
    // currently open (the only way a plugin can change NON-exposed internal
    // state with no trace in the tree at all - see autosaveToFile()'s own
    // declaration comment in ProjectController.h). Three plugin nodes prove
    // all three paths at once: `touched` gets a real setParam between saves;
    // `untouched` gets its live value changed directly on the raw processor
    // (simulating a plugin-GUI edit) with no tree touch and no open editor -
    // this change must be SKIPPED by the second autosave; `editorNode` gets
    // the identical direct-on-processor change, but with its editor open -
    // this one must still be captured.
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

        // Seed distinguishable, non-default starting values before the
        // first autosave, so a later "did the second autosave overwrite
        // this" check can't accidentally pass just because it matches the
        // fixture's 0.5 construction-time default.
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

        // First autosave: all three nodes are freshly instantiated (never
        // saved before), so every one of them is already "touched" via the
        // tree (loadPlugin's own addNode, plus the setParam calls above) and
        // gets captured regardless of the editor-open check.
        controller.autosaveToFile (tempFile.file);
        expect (waitForWrite (0), "the background autosave write should land on disk within the timeout");
        expect (! controller.isDirty(), "a successful autosave should clear isDirty");
        const auto sizeAfterFirstSave = tempFile.file.getSize();

        // Between saves: `touched` gets a real setParam (an ordinary
        // macro-knob edit, still visible to the tree). `untouched` and
        // `editorNode` are changed DIRECTLY on the raw live processor,
        // bypassing ProjectController/the tree entirely - the same
        // mechanism a plugin's own native GUI uses
        // (RangedAudioParameter::setValueNotifyingHost, per
        // LoomTestPluginProcessor's own class comment) - so neither touches
        // saveTouchedTracker at all. Only `editorNode` also has its editor
        // window opened before this second save.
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

    // M-MIDI.6: MidiMappingManager itself lives in MidiBridge, not
    // ProjectController (see its own class comment on why it's deliberately
    // not ValueTree-backed) - so this exercises exactly the surface
    // MainComponent actually calls: persistMidiMappings()/
    // loadPersistedMidiMappings(), the same "separate instance talking only
    // through a real file on disk" discipline runSaveLoadRoundTripTest above
    // already uses for the rest of a project.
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
        mapping.relativeAccumulated = 0.9f;   // deliberately off-center - see the non-persistence assertion below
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
        controller.setParam (gain, 1, 0.33f);   // Gain's default is 0.8 - deliberately non-default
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

        // DSP-level proof, same discipline as runDuplicateClonesLivePluginStateTest.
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

        // No "default" preset saved yet - behaves exactly like addNode().
        const auto plain = controller.addNodeWithDefaultPreset (NodeKind::Gain, { 0.0f, 0.0f }, invalidNodeId,
                                                                testSampleRate, testBlockSize, presetsRoot.dir);
        expect (plain != invalidNodeId, "adding a node with no default preset should still succeed");
        expectWithinAbsoluteError (paramValue (plain), 0.0f, 1.0e-4f,
                                   "with no default preset the node has Gain's own built-in default");

        // Save a non-default value as the kind's "default" preset.
        controller.setParam (plain, 1, 0.42f);
        const auto saved = controller.saveNodeAsPreset (plain, presetsRoot.dir, "default");
        expect (saved.ok, "saving the default preset should succeed: " + saved.error);

        // A fresh add of the same kind now materializes from that preset.
        const auto fromDefault = controller.addNodeWithDefaultPreset (NodeKind::Gain, { 40.0f, 40.0f }, invalidNodeId,
                                                                      testSampleRate, testBlockSize, presetsRoot.dir);
        expect (fromDefault != invalidNodeId && fromDefault != plain, "the new node should be a distinct node");
        expectWithinAbsoluteError (paramValue (fromDefault), 0.42f, 1.0e-4f,
                                   "a fresh node of this kind now loads the saved 'default' preset, not the 0.8 built-in");

        expect (controller.canUndo());
        controller.undo (testSampleRate, testBlockSize);
        expect (! controller.getGraphModel().containsNode (fromDefault),
                "one undo removes the whole default-preset-created node");

        // A kind with no default preset saved is untouched by this path.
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
        controller.setParam (memberA, 1, 0.33f);   // Gain's default is 0.8 - deliberately non-default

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

        // Relative layout preserved: memberB started 100px to the right of
        // memberA; the same offset should survive the restore's single
        // translation delta.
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

        // An edge from a member to a node OUTSIDE the group - not meaningful
        // outside the original project, must never appear in the saved file.
        const auto externalEdge = controller.connectEdge (member, 2, external, 1);
        expect (externalEdge != invalidEdgeId, "the external edge should connect before saving");

        // A MIDI mapping targeting the member - also never captured (lives
        // entirely outside NodeDescriptor, same exclusion saveNodeAsPreset's
        // own single-node path already has for MIDI mappings).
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

        // Restore the SAME preset file twice into the same project - the
        // classic id-collision hazard this guards against: if restore ever
        // reused a captured id verbatim instead of minting a fresh one via
        // nextNodeId, the second restore would silently clobber the first's
        // nodes.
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

    // The save-side half of the "a duplicated Sampler silently corrupts the
    // project file" bug: duplicateNodeNoTransaction() calls loadSample() on
    // the fresh id BEFORE mirrorDuplicatedNodesAndEdges() mirrors it, and
    // loadSample()'s own projectState.replaceNode() APPENDS a <Node> child
    // for an id it doesn't find (it does not "harmlessly no-op", as that
    // call site's comment used to claim). The mirror pass then appends a
    // SECOND child with the same id. Nothing surfaces until the file is
    // saved and opened again - see runDuplicateNodeIdInFileLoadsCleanlyTest.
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

        // The child that survives must be the FINAL descriptor (the mirror
        // pass's), not the stale mid-duplicate one loadSample left behind -
        // that stale copy carries the pre-offset canvas position.
        auto doc = juce::XmlDocument::parse (xml);
        expect (doc != nullptr);
        if (doc == nullptr)
            return;

        for (auto* child : doc->getChildIterator())
            if (child->hasTagName ("Node") && (NodeId) child->getIntAttribute ("id") == (int) copy)
                expectWithinAbsoluteError ((float) child->getDoubleAttribute ("x"), 24.0f, 1.0e-3f,
                                           "the surviving child should be the offset duplicate, not a stale pre-offset mirror");
    }

    // The load-side half: whatever produced it, a tree carrying two <Node>
    // children with the same id must not take the app down. GraphModel::
    // addLiveNode() used to hand the second one's freshly-built processor to
    // juce::AudioProcessorGraph::addNode(), which rejects an already-used
    // NodeID by DESTROYING the processor it was handed and returning
    // nullptr - leaving addLiveNode's own `rawProcessor` dangling, then
    // dynamic_cast-ing and setParamValue()-ing through it. In a Release
    // build (jassert compiled out) that is a silent access violation at
    // project-open time, which is exactly what it looked like in the field.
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

            // Hand-corrupt the file exactly the way the duplicate-Sampler
            // bug does: a second <Node> child with an id already present,
            // carrying STALE state, ahead of the live one.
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

        // The LAST child wins - that is the one every post-duplication edit
        // (position, params, sample path) actually landed on, and the one
        // rebuildIndices() already treats as authoritative.
        expectWithinAbsoluteError (desc->canvasPosition.x, 5.0f, 1.0e-3f,
                                   "the live (last) child should win over the stale prepended one");

        // And the node must have a real live processor - the crash was
        // exactly the case where it silently didn't.
        expect (loader.getGraphModel().getLiveProcessor (savedGainId) != nullptr,
                "the restored node should have a live processor");

        // Re-saving must emit a repaired file, not carry the duplicate forward.
        expectEquals (countNodeChildrenWithId (loader.dumpProjectXml(), savedGainId), 1,
                      "a re-save of the repaired project should carry exactly one child for that id");
    }
};

static ProjectPersistenceTests projectPersistenceTests;

} // namespace loom
