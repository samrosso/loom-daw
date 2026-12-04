#include "ProjectController.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Persistence/ProjectState.h"
#include "../Graph/TransportState.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/MidiTransposeProcessor.h"
#include "../Nodes/MidiVelocityProcessor.h"
#include "../Nodes/MidiClockProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/SequencerProcessor.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <set>

#include <algorithm>

namespace loom
{

namespace
{
    // Deletes its file on scope exit regardless of how the test returns -
    // same precedent as ProjectPersistenceTests.cpp's TempProjectFile.
    struct TempWavFile
    {
        juce::File file { juce::File::createTempFile (".wav") };
        ~TempWavFile() { file.deleteFile(); }
    };

    // Resampler node design: ProjectPersistenceTests.cpp's own TempProjectFile,
    // duplicated here rather than shared across the two anonymous namespaces
    // (a real save location is what fixes
    // ProjectController::recordingsFolderForCurrentProject() to a
    // sibling "Recorded Takes" folder next to it, instead of the real
    // per-machine userApplicationDataDirectory - the same hazard
    // TempProjectFile's own comment there already documents for other
    // tests). Also removes that sibling folder on scope exit, which plain
    // TempProjectFile does not need to (no other node kind writes a real
    // file next to the project during a unit test).
    struct TempProjectFileWithRecordings
    {
        juce::File file { juce::File::createTempFile (".loomproj") };
        ~TempProjectFileWithRecordings()
        {
            file.getSiblingFile ("Recorded Takes").deleteRecursively();
            file.deleteFile();
        }
    };

    // Writes a short, constant-level mono WAV file to disk - deterministic
    // under SamplerProcessor's linear-interpolated resampling at any
    // playback rate, same rationale as SamplerProcessorTests.cpp's own
    // makeConstantSample().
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

    // Explicit +/- input buttons pass: MidiSwitch inputs deliberately don't
    // renumber on removal (GraphModel::removeMidiSwitchInput's own doc
    // comment), so "how many inputs does this node have right now" always
    // needs a real scan rather than desc->ports.size() - 1 for the Midi-Out.
    // isSwitchableMidiSwitchInputPort also excludes the fixed, non-growable
    // "Trigger In" port, added by the Trigger-mode pass — it's Midi/In too,
    // but not one of the numbered switchable inputs this counts.
    int countMidiInPorts (const NodeDescriptor& desc)
    {
        int count = 0;
        for (const auto& p : desc.ports)
            if (isSwitchableMidiSwitchInputPort (p))
                ++count;
        return count;
    }
}

class ProjectControllerTests final : public juce::UnitTest
{
public:
    ProjectControllerTests() : juce::UnitTest ("ProjectController", "Loom") {}

    void runTest() override
    {
        beginTest ("addNode assigns sequential ids and builds the M2 node catalogue");
        runAddNodeTest();

        beginTest ("pause parks the play head where it stopped; resume plays from the last Stop unless a seek came since");
        runPauseResumeTest();

        beginTest ("addMacroKnob grows a Macro up to 16 knobs and refuses past the cap, each as its own undo step");
        runMacroAddKnobTest();

        beginTest ("removeMacroKnob renumbers the surviving knobs, drops their edges, and refuses the last one");
        runMacroRemoveKnobTest();

        beginTest ("removeButtonMacroButton never renumbers a surviving button's id, drops only the removed "
                   "button's own edges, and refuses the last one");
        runButtonMacroRemoveButtonTest();

        beginTest ("removeNode removes from both GraphModel and the tree, including edges");
        runRemoveNodeTest();

        beginTest ("connectEdge only touches the tree when GraphModel accepts the connection");
        runConnectEdgeTest();

        beginTest ("setParam mirrors the clamped value, not the raw input");
        runSetParamClampMirrorTest();

        beginTest ("M-MIDI.4: applyMidiMappingValue denormalizes into the param's range and pushes live only, no undo transaction");
        runApplyMidiMappingValueTest();

        beginTest ("M-MIDI.9: applyMidiMappingValue in pickup mode ignores a message until it catches up to the live value, "
                   "then tracks 1:1, and re-arms after an external change");
        runApplyMidiMappingValuePickupTest();

        beginTest ("M-MIDI.9: applyMidiMappingValue in scale mode anchors on first contact and converges hw/target extremes together");
        runApplyMidiMappingValueScaleTest();

        beginTest ("M-MIDI.5: syncMidiModulationRoutes wires a MidiMapping into a real ModulationRouter route, "
                   "re-syncs on amount edits, and never routes a stepped target");
        runMidiModulationDepthTest();

        beginTest ("undo/redo resync GraphModel from the tree, preserving edge ids exactly");
        runUndoRedoTest();

        beginTest ("dropping a node on a wire is one undo step, moved node included");
        runSpliceNodeOntoEdgeUndoTest();

        beginTest ("dissolveNode bridges and removes the node as one undo step");
        runDissolveNodeUndoTest();

        beginTest ("moveNodes is one undo step, with no graph rebuild");
        runMoveNodesUndoTest();

        beginTest ("undoing a param change keeps the same live processor");
        runUndoParamKeepsLiveProcessorTest();

        beginTest ("undo/redo of a wire is a delta: unrelated live processors survive, edge id is preserved");
        runUndoEdgeFastPathTest();

        beginTest ("undo/redo of a node addition is a delta: unrelated live processors survive");
        runUndoNodeAddFastPathTest();

        beginTest ("undoing a node removal restores the node and its edge without touching other live processors");
        runUndoNodeRemoveFastPathTest();

        beginTest ("undo/redo of an edge amount and a tempo change keeps every live processor");
        runUndoEdgeAmountAndTempoDeltaTest();

        beginTest ("sample decode cache: one decode per file, a changed file decodes again");
        runSampleDecodeCacheTest();

        beginTest ("a step the per-node delta can't apply still lands via the full rebuild");
        runUndoDeltaFallbackTest();

        beginTest ("a partial rebuild keeps every untouched processor and matches a full load");
        runUndoPartialRebuildTest();

        beginTest ("addMixerInput grows to the 16-input cap, persists, undoes as its own step");
        runMixerAddInputTest();

        beginTest ("removeMixerInput fully renumbers every surviving input after the removed one, "
                   "re-pointing both an audio edge and a Level's own modulation edge");
        runMixerRemoveInputTest();

        beginTest ("addMidiSwitchInput grows a MidiSwitch up to 8 inputs, reusing freed ids, and refuses past the cap");
        runMidiSwitchAddInputTest();

        beginTest ("removeMidiSwitchInput drops the edge and prunes Rotation/Weights without touching survivors' ids, and refuses below the floor");
        runMidiSwitchRemoveInputTest();

        beginTest ("duplicateNode clones a node's params/position as a new id, as a single undo step");
        runDuplicateNodeTest();

        beginTest ("duplicateNode clones a Sampler's loaded audio file, not just an empty node");
        runDuplicateSamplerNodeTest();

        beginTest ("a real Resampler capture drains into a real section, round-trips through save/load, and Convert to Sampler computes the right Start fraction");
        runResamplerCaptureConvertAndPersistenceTest();

        beginTest ("Resampler replace-mode conversion rewires Trigger In/Audio Out and drops Audio In; copy-mode leaves the Resampler and its edges intact");
        runResamplerConvertRewiringTest();

        beginTest ("Length keeps slicing a running session into segments of one shared WAV, and export cuts a segment back out");
        runResamplerLengthSlicingSessionTest();

        beginTest ("duplicateNode on a Group deep-copies every member, recursively, onto a new Group");
        runDuplicateGroupTest();

        beginTest ("duplicateNodes re-creates edges between duplicated nodes, as a single undo step");
        runDuplicateNodesPreservesInternalEdgesTest();

        beginTest ("duplicateNodes carries a modulated target's base value onto the copy's modulation route, not a never-seeded 0");
        runDuplicateNodesSeedsModulationBaseValueTest();

        beginTest ("createGroup collapses selected nodes into a Group + auto-created Group Input/Output, as one undo step");
        runCreateGroupTest();

        beginTest ("createGroup auto-creates boundary ports/cables for edges that already crossed the new group, as one undo step");
        runCreateGroupAutoWiresBoundaryEdgesTest();

        beginTest ("ungroupNode promotes a nested group's members exactly one level up, not to root, and removes its own Group Input/Output");
        runUngroupNestedTest();

        beginTest ("removeNode on a Group deletes its whole contents, nested groups included, as one undo step");
        runRemoveNodeOnGroupTest();

        beginTest ("un-exposing a param re-exposed through nested Groups removes the outer mirror too, as one undo step");
        runNestedUnexposeCascadeTest();

        beginTest ("deleting or ungrouping under nested exposures leaves no dead outer mirror, and a saved one is dropped on load");
        runNestedUnexposeRemoveTest();

        beginTest ("addGroupPort/removeGroupPort/renameGroupPort keep a Group Input/Output node's ports and its parent's mirrored copy in sync, each as one undo step");
        runGroupPortEditingTest();

        beginTest ("addGroupPort accepts PortKind::Control like Audio/MIDI, delivers real modulation across the boundary, and the boundary port/edges survive an XML round-trip");
        runGroupPortEditingControlKindTest();

        beginTest ("setGroupParamExposed mirrors a member's param onto its parent Group as one undo step, survives undo/redo's tree resync in sync on both sides, and cleans up on member/Group removal");
        runSetGroupParamExposedTest();

        beginTest ("Macro knobs exposed on a Group: rename follows, removal re-points survivors and drops the removed knob's mirror, one undo step each");
        runMacroKnobGroupExposeTest();

        beginTest ("setControlTarget accepts a Group's exposed-param mirror as its own independent modulation target, persists, and is cleaned up on un-expose");
        runControlTargetOnGroupMirrorTest();

        beginTest ("newProject discards the current graph and rebuilds the same default Output+Mixer starting point as a fresh ProjectController, with tempo/dirty/currentProjectFile/undo-history all reset");
        runNewProjectTest();

        beginTest ("addAudioLoopTrack grows a real live bus via AudioProcessor::addBus, persists, undoes as its own step");
        runAudioLoopAddTrackTest();

        beginTest ("removeAudioLoopTrack renumbers every surviving track after the removed one and shrinks the live bus count, refusing below the one-track floor");
        runAudioLoopRemoveTrackTest();

        beginTest ("setAudioLoopTracks resolves clips through the sample cache into a real live render, survives a missing file, and round-trips through the project XML");
        runAudioLoopSetTracksAndCacheTest();

        beginTest ("AudioLoop editor Tier 1: solo resolution silences every unsoloed track, and mute beats solo on the same track");
        runAudioLoopSoloResolutionTest();

        beginTest ("createPianoRollFromMidiRecorderTake makes a new PianoRoll from a take, leaving the recorder's pattern alone, and both round-trip through the project XML while take history does not");
        runMidiRecorderRestoreAndPersistenceTest();

        beginTest ("Piano Roll mod lanes add and remove Control Out ports, with their edges, in one undo step");
        runPianoRollModLaneTest();

        beginTest ("setSequencerRate rescales the whole stored pattern to match the new step length, preserving "
                   "each step's on/off state and Decay fraction, as a single undo step");
        runSetSequencerRateTest();

    }

private:
    // Gain inside Inner inside Outer, its first param exposed onto Inner and
    // Inner's mirror exposed onto Outer.
    struct NestedExposure
    {
        NodeId gain = invalidNodeId, inner = invalidNodeId, outer = invalidNodeId;
        uint32_t gainParam = 0, innerMirror = 0, outerMirror = 0;
    };

    NestedExposure makeNestedExposure (ProjectController& controller)
    {
        NestedExposure n;
        n.gain = controller.addNode (NodeKind::Gain, {});
        n.inner = controller.createGroup ({ n.gain }, "Inner");
        n.outer = controller.createGroup ({ n.inner }, "Outer");
        n.gainParam = controller.getGraphModel().getNodeDescriptor (n.gain)->params[0].id;
        if (const auto m1 = controller.setGroupParamExposed (n.gain, n.gainParam, true))
        {
            n.innerMirror = m1->id;
            if (const auto m2 = controller.setGroupParamExposed (n.inner, m1->id, true))
                n.outerMirror = m2->id;
        }
        return n;
    }

    static bool hasParam (const NodeDescriptor* d, uint32_t paramId)
    {
        return d != nullptr && std::any_of (d->params.begin(), d->params.end(),
                                            [paramId] (const ParamDescriptor& p) { return p.id == paramId; });
    }

    void runNestedUnexposeCascadeTest()
    {
        ProjectController controller;
        const auto& model = controller.getGraphModel();
        const auto n = makeNestedExposure (controller);
        expect (n.innerMirror != 0 && n.outerMirror != 0, "both mirrors exist");

        expect (controller.setGroupParamExposed (n.gain, n.gainParam, false).has_value());
        expect (! hasParam (model.getNodeDescriptor (n.inner), n.innerMirror), "the inner mirror is gone");
        expect (! hasParam (model.getNodeDescriptor (n.outer), n.outerMirror), "the outer mirror goes with it");

        // The ProjectState half matches: a reload has no dead mirror either.
        GraphModel reloaded;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()));
        state.loadInto (reloaded);
        expect (! hasParam (reloaded.getNodeDescriptor (n.outer), n.outerMirror));

        controller.undo (44100.0, 512);
        expect (hasParam (model.getNodeDescriptor (n.inner), n.innerMirror), "one undo brings the inner mirror back");
        expect (hasParam (model.getNodeDescriptor (n.outer), n.outerMirror), "and the outer one, in the same step");
    }

    void runNestedUnexposeRemoveTest()
    {
        {
            ProjectController controller;
            const auto n = makeNestedExposure (controller);
            controller.removeNode (n.gain);
            expect (! hasParam (controller.getGraphModel().getNodeDescriptor (n.outer), n.outerMirror),
                    "deleting the source removes the outer mirror");
        }
        {
            ProjectController controller;
            const auto n = makeNestedExposure (controller);
            expect (controller.ungroupNode (n.inner));
            expect (! hasParam (controller.getGraphModel().getNodeDescriptor (n.outer), n.outerMirror),
                    "ungrouping the inner Group removes the outer mirror that pointed at it");
        }
        {
            // A dead mirror an older version saved: its inner mirror is gone.
            ProjectController controller;
            const auto n = makeNestedExposure (controller);
            auto tree = juce::ValueTree::fromXml (controller.dumpProjectXml());
            for (auto node : tree)
                if (static_cast<NodeId> (static_cast<int64_t> (node.getProperty ("id"))) == n.inner)
                    for (int c = node.getNumChildren() - 1; c >= 0; --c)
                        if (node.getChild (c).getType().toString() == "Param")
                            node.removeChild (c, nullptr);

            expectEquals (ProjectState::dropDeadGroupMirrors (tree), 1, "the outer mirror is dead and dropped");
            expectEquals (ProjectState::dropDeadGroupMirrors (tree), 0, "a second pass is a no-op");
        }
    }

    void runAddNodeTest()
    {
        ProjectController controller;

        // ProjectController's constructor already adds a default Output
        // node (id 1) and a default Mixer node (id 2) pre-wired into it, so
        // a brand-new project starts with a real audio destination *and*
        // somewhere obvious to route into on the canvas - see its own
        // comment. Ids here start from 3, not 1, to account for both.
        const auto gain = controller.addNode (NodeKind::Gain, { 10.0f, 20.0f });
        const auto pan = controller.addNode (NodeKind::Pan, { 30.0f, 40.0f });
        const auto mixer = controller.addNode (NodeKind::Mixer, { 50.0f, 60.0f });

        expect (gain == 3 && pan == 4 && mixer == 5, "ids should be assigned sequentially after the default Output (1) and Mixer (2) nodes");

        const auto* gainDesc = controller.getGraphModel().getNodeDescriptor (gain);
        expect (gainDesc != nullptr, "gain node should exist in GraphModel");
        expectEquals (gainDesc->ports.size(), (size_t) 2, "gain should have 2 ports");
        expectEquals (gainDesc->params.size(), (size_t) 1, "gain should have 1 param");
        expectEquals (gainDesc->canvasPosition.x, 10.0f, "gain position should match what was passed in");

        const auto* mixerDesc = controller.getGraphModel().getNodeDescriptor (mixer);
        expect (mixerDesc != nullptr, "mixer node should exist in GraphModel");
        expectEquals (mixerDesc->ports.size(), (size_t) 3, "mixer should have 2 inputs + 1 output");
        expectEquals (mixerDesc->params.size(), (size_t) 6, "mixer should have 2 level params + 2 mute params + 2 rec params");
    }

    void runMacroAddKnobTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});

        expect (controller.addMacroKnob (macro), "adding a second knob should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (macro);
        expectEquals (desc->params.size(), (size_t) 2, "the node should now have two knobs");
        expectEquals (desc->ports.size(), (size_t) 2, "each knob brings its own Control Out port");
        expectEquals ((int) desc->params[1].id, 2, "the second knob's param id should be 2");
        expectEquals ((int) desc->ports[1].id, 2, "the second knob's port id should match its param id");
        expect (desc->ports[1].kind == PortKind::Control && desc->ports[1].direction == PortDirection::Out,
               "the grown port should itself be a Control output");

        // Fill to the cap, then prove the cap actually holds.
        for (int i = 3; i <= MacroProcessor::maxKnobs; ++i)
            expect (controller.addMacroKnob (macro), "growing to knob " + juce::String (i) + " should succeed");

        expectEquals (controller.getGraphModel().getNodeDescriptor (macro)->params.size(),
                      (size_t) MacroProcessor::maxKnobs, "the node should reach exactly 16 knobs");
        expect (! controller.addMacroKnob (macro), "a 17th knob must be refused");
        expectEquals (controller.getGraphModel().getNodeDescriptor (macro)->params.size(),
                      (size_t) MacroProcessor::maxKnobs, "a refused add must not have changed anything");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (fromTree.getNodeDescriptor (macro)->ports.size(), (size_t) MacroProcessor::maxKnobs,
                      "every grown knob's port must be persisted in the tree too");
        expectEquals (fromTree.getNodeDescriptor (macro)->params.size(), (size_t) MacroProcessor::maxKnobs,
                      "every grown knob's param must be persisted in the tree too");

        // Adding a knob is its own standalone user gesture, so it's its own
        // undo step - unlike a Mixer input's growth, which folds into the
        // connect() that triggered it.
        controller.undo (44100.0, 512);
        expectEquals (controller.getGraphModel().getNodeDescriptor (macro)->params.size(),
                      (size_t) (MacroProcessor::maxKnobs - 1), "one undo should remove exactly one knob");
    }

    void runMacroRemoveKnobTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        expect (controller.addMacroKnob (macro), "second knob");
        expect (controller.addMacroKnob (macro), "third knob");

        // Name knob 3 distinctively so the renumber can be checked by NAME,
        // not just by count - a knob's identity should follow it down.
        expect (controller.renameMacroKnob (macro, 3, "Third"), "renaming knob 3 should succeed");

        // Wire knob 3's Control Out into a Filter's Cutoff, so removing knob
        // 2 (which renumbers 3 -> 2) must drop that now-stale edge.
        const auto filter = controller.addNode (NodeKind::Filter, {});
        const auto controlPort = controller.setControlTarget (filter, FilterProcessor::cutoffParamId, true);
        expect (controlPort.has_value(), "making Cutoff a modulation target should succeed");
        const auto modEdge = controller.connectEdge (macro, 3, filter, controlPort->id);
        expect (modEdge != invalidEdgeId, "wiring knob 3's Mod Out into Cutoff should succeed");

        expect (controller.removeMacroKnob (macro, 2), "removing the middle knob should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (macro);
        expectEquals (desc->params.size(), (size_t) 2, "the node should be down to two knobs");
        expectEquals (desc->ports.size(), (size_t) 2, "the removed knob's port should be gone too");

        // Knob ids stay dense: the old knob 3 is now knob 2, carrying its
        // user-given name with it.
        expectEquals ((int) desc->params[1].id, 2, "the surviving knob should have been renumbered to 2");
        expect (desc->params[1].name == "Third", "a renumbered knob must keep its user-given name");
        expectEquals ((int) desc->ports[1].id, 2, "its port must be renumbered in lockstep with its param");
        expect (desc->ports[1].name == "Third", "its port name must stay in lockstep too");

        expect (! controller.getGraphModel().containsEdge (modEdge),
               "an edge out of a renumbered/removed knob must be dropped, not left dangling");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (fromTree.getNodeDescriptor (macro)->params.size(), (size_t) 2,
                      "the removal must be persisted in the tree too");
        expect (! fromTree.containsEdge (modEdge), "the dropped edge must be gone from the tree too");

        // Down to the floor: a Macro always keeps at least one knob.
        expect (controller.removeMacroKnob (macro, 2), "removing down to one knob should succeed");
        expect (! controller.removeMacroKnob (macro, 1), "removing the last remaining knob must be refused");
        expectEquals (controller.getGraphModel().getNodeDescriptor (macro)->params.size(), (size_t) 1,
                      "a refused removal must not have changed anything");

        expect (! controller.removeMacroKnob (macro, 7), "an out-of-range knob index must be refused");
        expect (! controller.removeMacroKnob (filter, 1), "a non-Macro node must be refused");
    }

    void runButtonMacroRemoveButtonTest()
    {
        ProjectController controller;
        const auto buttonMacro = controller.addNode (NodeKind::ButtonMacro, {});
        expect (controller.addButtonMacroButton (buttonMacro), "second button");
        expect (controller.addButtonMacroButton (buttonMacro), "third button");

        // Name button 3 distinctively so a would-be renumber would be
        // visible immediately.
        expect (controller.renameButtonMacroButton (buttonMacro, 3, "Kick"), "renaming button 3 should succeed");

        // Wire button 3's Control Out into a Filter's Cutoff, so removing
        // button 2 must NOT drop it (unlike a Macro knob, ids never
        // renumber here) - only button 2's OWN edges should ever be at risk.
        const auto filter = controller.addNode (NodeKind::Filter, {});
        const auto controlPort = controller.setControlTarget (filter, FilterProcessor::cutoffParamId, true);
        expect (controlPort.has_value(), "making Cutoff a modulation target should succeed");
        const auto modEdge = controller.connectEdge (buttonMacro, ButtonMacroButtonProcessor::controlOutPortId (3),
                                                     filter, controlPort->id);
        expect (modEdge != invalidEdgeId, "wiring button 3's Control Out into Cutoff should succeed");

        expect (controller.removeButtonMacroButton (buttonMacro, 2), "removing the middle button should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (buttonMacro);
        expectEquals (desc->buttonMacroButtons.size(), (size_t) 2, "the node should be down to two buttons");
        expectEquals (desc->ports.size(), (size_t) 4, "the removed button's own port pair should be gone too");

        // Button ids are PERMANENT - unlike a Macro knob, button 3 stays
        // button 3 after button 2's removal, carrying its user-given name
        // and its own edge untouched.
        expect (std::any_of (desc->buttonMacroButtons.begin(), desc->buttonMacroButtons.end(),
                             [] (const ButtonMacroButton& b) { return b.id == 3 && b.name == "Kick"; }),
               "the surviving button must keep its own id (3) and user-given name (\"Kick\"), not be renumbered");
        expect (controller.getGraphModel().containsEdge (modEdge),
               "button 3's own edge must survive an UNRELATED button's removal - ids never renumber here");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (fromTree.getNodeDescriptor (buttonMacro)->buttonMacroButtons.size(), (size_t) 2,
                      "the removal must be persisted in the tree too");
        expect (fromTree.containsEdge (modEdge), "the surviving edge must still be in the tree too");

        // Down to the floor: a Button Macro always keeps at least one button.
        expect (controller.removeButtonMacroButton (buttonMacro, 3), "removing down to one button should succeed");
        expect (! controller.removeButtonMacroButton (buttonMacro, 1), "removing the last remaining button must be refused");
        expectEquals (controller.getGraphModel().getNodeDescriptor (buttonMacro)->buttonMacroButtons.size(), (size_t) 1,
                      "a refused removal must not have changed anything");

        expect (! controller.removeButtonMacroButton (buttonMacro, 99), "an unknown button id must be refused");
        expect (! controller.removeButtonMacroButton (filter, 1), "a non-ButtonMacro node must be refused");
    }

    void runRemoveNodeTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto edge = controller.connectEdge (a, 2, b, 1);

        expect (edge != invalidEdgeId, "connect should succeed for a valid gain-out -> gain-in edge");

        controller.removeNode (a);

        expect (! controller.getGraphModel().containsNode (a), "removed node should be gone from GraphModel");
        expect (! controller.getGraphModel().containsEdge (edge), "edge touching the removed node should also be gone");

        GraphModel fromTree;
        ProjectState state;
        // Rebuild independently from the controller's own XML dump to check
        // the tree agrees with GraphModel, not just that GraphModel is right.
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expect (! fromTree.containsNode (a), "removed node should also be gone from the tree");
        expect (fromTree.containsNode (b), "unrelated node should remain in the tree");
    }

    void runConnectEdgeTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});

        const auto badEdge = controller.connectEdge (a, 1, b, 1); // In -> In, wrong direction
        expect (badEdge == invalidEdgeId, "an invalid connection should be rejected");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (fromTree.getAllEdges().size(), (size_t) 1,
                      "a rejected connectEdge() must not leave a stray Edge in the tree beyond the default Mixer->Output one");

        const auto goodEdge = controller.connectEdge (a, 2, b, 1);
        expect (goodEdge != invalidEdgeId, "a valid connection should succeed");
        expect (controller.getGraphModel().containsEdge (goodEdge), "GraphModel should have the edge");
    }

    void runSetParamClampMirrorTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});

        // Knob double-click-to-reset (ParamDescriptor::resetValue): Gain's
        // real factory default (buildDescriptor's own 0 dB) must survive
        // setParam() moving the *current* value elsewhere - resetValue is
        // set once at construction and never touched again, unlike
        // defaultValue below, which despite its name IS the mutable current
        // value (see that field's own comment).
        expectWithinAbsoluteError (controller.getGraphModel().getNodeDescriptor (gain)->params[0].resetValue, 0.0f,
                                    1.0e-6f, "a freshly-built Gain node's resetValue should match its real default");

        controller.setParam (gain, 1, 20.0f); // out of Gain's [-60,12] dB range

        const auto* desc = controller.getGraphModel().getNodeDescriptor (gain);
        expectEquals (desc->params[0].defaultValue, 12.0f, "GraphModel should clamp to the param's max");
        expectWithinAbsoluteError (desc->params[0].resetValue, 0.0f, 1.0e-6f,
                                    "resetValue must not move just because the current value did");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* treeDesc = fromTree.getNodeDescriptor (gain);
        expectEquals (treeDesc->params[0].defaultValue, 12.0f,
                      "the tree must store the CLAMPED value (12.0), not the raw input (20.0) - "
                      "otherwise GraphModel and the tree disagree about the current value");
        expectWithinAbsoluteError (treeDesc->params[0].resetValue, 0.0f, 1.0e-6f,
                                    "resetValue must round-trip through save/load unchanged too");
    }

    void runApplyMidiMappingValueTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});   // param 1, range [-60, 12] dB, default 0 dB

        MidiMapping mapping;   // jump mode (default), non-relative (default) - unchanged M-MIDI.4 behavior
        mapping.id = 1;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;

        const auto atZero = controller.applyMidiMappingValue (mapping, 0.0f);
        expect (atZero.has_value(), "a known node/param should resolve");
        expectWithinAbsoluteError (*atZero, -60.0f, 1.0e-6f, "normalized 0.0 should denormalize to the range's start");

        const auto atOne = controller.applyMidiMappingValue (mapping, 1.0f);
        expectWithinAbsoluteError (*atOne, 12.0f, 1.0e-6f, "normalized 1.0 should denormalize to the range's end");

        const auto atHalf = controller.applyMidiMappingValue (mapping, 0.5f);
        expectWithinAbsoluteError (*atHalf, -24.0f, 1.0e-5f, "normalized 0.5 should denormalize to the range's midpoint");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (gain);
        expectWithinAbsoluteError (desc->params[0].defaultValue, -24.0f, 1.0e-5f,
                                    "the live descriptor should reflect the last applied value");

        // Jump-mode delivery must behave like previewParam(), not setParam()
        // - a hardware controller sweep can fire this dozens of times a
        // second, and ProjectState::setParam opens a new undo transaction on
        // every call (see its own comment), which would flood undo history.
        // Proven below by dumping the tree and confirming it still shows
        // Gain's ORIGINAL default, not any value applyMidiMappingValue
        // applied - canUndo() alone can't prove this, since addNode() above
        // already left undo history behind before applyMidiMappingValue was
        // ever called.
        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectWithinAbsoluteError (fromTree.getNodeDescriptor (gain)->params[0].defaultValue, 0.0f, 1.0e-6f,
                                    "the persisted tree must still show Gain's original default - "
                                    "applyMidiMappingValue is live-only, same contract as previewParam()");

        MidiMapping unknownNode = mapping;
        unknownNode.targetNodeId = 999999;
        expect (! controller.applyMidiMappingValue (unknownNode, 0.5f).has_value(),
                "an unknown node id should resolve to nullopt, not crash");

        MidiMapping unknownParam = mapping;
        unknownParam.targetParamId = 999999;
        expect (! controller.applyMidiMappingValue (unknownParam, 0.5f).has_value(),
                "an unknown param id on a known node should resolve to nullopt, not crash");
    }

    void runApplyMidiMappingValuePickupTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});   // param 1, range [-60, 12] dB, default 0 dB -> fraction 60/72

        MidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;
        mapping.takeoverMode = MidiTakeoverMode::pickup;

        // Hardware starts far below the target's current fraction (0.833) -
        // every message on the low side should be ignored (no crossing, not
        // close enough) until it actually reaches/crosses that fraction.
        expect (! controller.applyMidiMappingValue (mapping, 0.0f).has_value(),
                "pickup: a message on the wrong side of the target's value, not yet close, should be ignored");
        expectWithinAbsoluteError (controller.getGraphModel().getNodeDescriptor (gain)->params[0].defaultValue, 0.0f, 1.0e-6f,
                                    "an ignored pickup message must leave the target completely untouched");

        expect (! controller.applyMidiMappingValue (mapping, 0.1f).has_value(),
                "pickup: still below the target's fraction (0.833) - still ignored");

        // Close enough (within one MIDI step, 1/127 ~= 0.0079) counts as caught up too.
        const auto caughtUp = controller.applyMidiMappingValue (mapping, 60.0f / 72.0f);
        expect (caughtUp.has_value(), "pickup: landing within one MIDI step of the target's value should catch up");

        // Once caught up, every further message applies directly (1:1), same as jump mode.
        const auto afterCatchUp = controller.applyMidiMappingValue (mapping, 0.9f);
        expect (afterCatchUp.has_value(), "pickup: once caught up, a message should apply directly");
        expectWithinAbsoluteError (*afterCatchUp, 4.8f, 1.0e-5f, "0.9 should denormalize to 4.8 dB once caught up");

        // An external change (not through this mapping) desyncs it again -
        // simulated directly via previewParam, same as a mouse drag or
        // automation would do.
        controller.previewParam (gain, 1, -60.0f);
        expect (! controller.applyMidiMappingValue (mapping, 0.5f).has_value(),
                "pickup: an external change should re-arm the dead zone, so a message not yet crossing 0.0 is ignored");
    }

    void runApplyMidiMappingValueScaleTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});   // param 1, range [-60, 12] dB, default 0 dB -> fraction 60/72

        MidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;
        mapping.takeoverMode = MidiTakeoverMode::scale;

        // First message anchors (hw=0.4, target=0.833) - by definition it
        // must apply EXACTLY the target's current value, not hw's own raw
        // position, since scale mode has no dead zone but also must not
        // jump on first contact.
        const auto anchorResult = controller.applyMidiMappingValue (mapping, 0.4f);
        expect (anchorResult.has_value(), "scale: the anchoring message should still apply (no dead zone)");
        expectWithinAbsoluteError (*anchorResult, 0.0f, 1.0e-5f,
                                    "scale: the anchor message must reproduce the target's own current value exactly");

        // Moving hw to its max (1.0) must bring the target to ITS max (12 dB) exactly.
        const auto atMax = controller.applyMidiMappingValue (mapping, 1.0f);
        expectWithinAbsoluteError (*atMax, 12.0f, 1.0e-5f, "scale: hw reaching 1.0 should bring the target to its own max");

        // Moving hw back down to the anchor point returns the target to the anchor's own value.
        const auto backToAnchor = controller.applyMidiMappingValue (mapping, 0.4f);
        expectWithinAbsoluteError (*backToAnchor, 0.0f, 1.0e-5f,
                                    "scale: returning hw to the anchor fraction should return the target to the anchor value");

        // Moving hw to its min (0.0) must bring the target to ITS min (-60 dB) exactly.
        const auto atMin = controller.applyMidiMappingValue (mapping, 0.0f);
        expectWithinAbsoluteError (*atMin, -60.0f, 1.0e-5f, "scale: hw reaching 0.0 should bring the target to its own min");
    }

    void runMidiModulationDepthTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});   // param 1, range [-60, 12] dB, default 0 dB

        MidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;
        mapping.amount = 1.0f;
        mapping.unipolar = true;
        controller.syncMidiModulationRoutes ({ mapping });

        // normalizedValue 1.0 -> bipolar +1.0 -> under unipolar remap,
        // modLast = 1.0 -> full range width (72 dB) added on top of base
        // (0 dB, Gain's real default) - same math GraphModelTests.cpp's own
        // runMidiModulationRoutingTest already verifies directly against
        // ModulationRouter; this test's own job is proving ProjectController
        // wires MidiMapping -> GraphModel::MidiModulationRoute correctly,
        // not re-deriving the router's math.
        controller.updateMidiMappingSourceValue (1, 1.0f);
        controller.getModulationRouter().deliverBlock();   // non-const overload - see its own declaration comment

        const auto live = controller.getGraphModel().getModulationRouter().tryGetLiveValue (gain, 1);
        expect (live.has_value(), "a synced MIDI mapping should produce a live-readable value");
        if (live.has_value())
            expectWithinAbsoluteError (*live, 12.0f, 0.01f,
                                       "unipolar amount=1.0 at full-scale MIDI input should push Gain to its "
                                       "range max, clamped from base(0) + 1.0*72");

        // Editing amount/unipolar via the same setters MidiMappingManager
        // exposes, then re-syncing (mirroring MidiBridge's own
        // mappingsChanged-triggered flow) should be reflected on the next
        // deliverBlock().
        mapping.amount = 0.0f;
        controller.syncMidiModulationRoutes ({ mapping });
        controller.getModulationRouter().deliverBlock();   // non-const overload - see its own declaration comment
        const auto liveAfterZeroAmount = controller.getGraphModel().getModulationRouter().tryGetLiveValue (gain, 1);
        expect (liveAfterZeroAmount.has_value());
        if (liveAfterZeroAmount.has_value())
            expectWithinAbsoluteError (*liveAfterZeroAmount, 0.0f, 0.01f,
                                       "re-syncing with amount 0 should leave the target at its base value");

        // A stepped target must never get a live route, even if handed to
        // syncMidiModulationRoutes - GraphModel::republishModulationRoutes()
        // is the authoritative gate (see its own comment), not this method.
        const auto scaleFit = controller.addNode (NodeKind::ScaleFit, {});   // Root/Scale params are both stepped
        MidiMapping steppedMapping;
        steppedMapping.id = 2;
        steppedMapping.targetNodeId = scaleFit;
        steppedMapping.targetParamId = ScaleFitProcessor::rootParamId;
        steppedMapping.amount = 1.0f;
        controller.syncMidiModulationRoutes ({ mapping, steppedMapping });
        controller.updateMidiMappingSourceValue (2, 1.0f);
        controller.getModulationRouter().deliverBlock();   // non-const overload - see its own declaration comment
        expect (! controller.getGraphModel().getModulationRouter().tryGetLiveValue (scaleFit, ScaleFitProcessor::rootParamId).has_value(),
                "a stepped target should never get a live MIDI-driven modulation route built for it");
    }

    void runUndoRedoTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        expect (controller.canUndo(), "undo should be available after adding nodes");

        const auto edge = controller.connectEdge (a, 2, b, 1);
        expect (edge != invalidEdgeId, "connect should succeed");
        expect (controller.getGraphModel().containsEdge (edge), "GraphModel should have the edge before undo");

        controller.undo (44100.0, 512); // undoes the connect - no plugin nodes here, so these are unused

        expect (! controller.getGraphModel().containsEdge (edge),
               "GraphModel must be resynced after undo() - the edge should be gone, not just the tree entry");
        expect (controller.getGraphModel().containsNode (a) && controller.getGraphModel().containsNode (b),
               "undoing the connect should not affect the nodes");

        controller.redo (44100.0, 512);

        expect (controller.getGraphModel().containsEdge (edge),
               "GraphModel must be resynced after redo() too");
        expectEquals (controller.getGraphModel().getEdge (edge)->fromNode, a,
                      "the redone edge must carry the exact same id and endpoints as before undo");
    }

    void runSpliceNodeOntoEdgeUndoTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto dropped = controller.addNode (NodeKind::Gain, {});
        const auto extra = controller.addNode (NodeKind::Gain, {});
        const auto& graph = controller.getGraphModel();

        const auto wire = controller.connectEdge (a, 2, b, 1);
        const auto ownWire = controller.connectEdge (dropped, 2, extra, 1);
        controller.moveNode (dropped, { 10.0f, 20.0f });
        const auto edgesBefore = graph.getAllEdges().size();
        const auto* liveBefore = graph.getLiveProcessor (a);

        const auto legs = controller.spliceNodeOntoEdge (dropped, wire, 1, 2, { { dropped, { 300.0f, 400.0f } } }, false);
        expect (legs.has_value(), "the splice should succeed");
        if (! legs.has_value())
            return;

        expect (! graph.containsEdge (wire), "the spliced wire should be gone");
        expect (graph.containsEdge (legs->first) && graph.containsEdge (legs->second), "both legs should exist");
        expectEquals (graph.getNodeDescriptor (dropped)->canvasPosition.x, 300.0f, "the drag should apply");

        // One Undo reverts the drop as a whole, whatever else the node has.
        controller.undo (44100.0, 512);
        expect (graph.containsEdge (wire), "one undo should restore the wire");
        expect (! graph.containsEdge (legs->first) && ! graph.containsEdge (legs->second),
                "one undo should remove both legs");
        expect (graph.containsEdge (ownWire), "one undo should leave the node's other wires alone");
        expectEquals ((int) graph.getAllEdges().size(), (int) edgesBefore, "one undo should restore the edge count");
        expectEquals (graph.getNodeDescriptor (dropped)->canvasPosition.x, 10.0f, "one undo should put the node back");
        expectEquals (graph.getNodeDescriptor (dropped)->canvasPosition.y, 20.0f, "one undo should put the node back");
        expect (graph.getLiveProcessor (a) == liveBefore, "undoing a drop must not rebuild the graph");

        controller.redo (44100.0, 512);
        expect (! graph.containsEdge (wire), "redo should remove the wire again");
        expect (graph.containsEdge (legs->first) && graph.containsEdge (legs->second), "redo should restore both legs");
        expectEquals (graph.getNodeDescriptor (dropped)->canvasPosition.x, 300.0f, "redo should reapply the drag");
        expect (graph.getLiveProcessor (a) == liveBefore, "redoing a drop must not rebuild the graph");
    }

    void runDissolveNodeUndoTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto mid = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto extra = controller.addNode (NodeKind::Gain, {});
        const auto& graph = controller.getGraphModel();

        const auto inWire = controller.connectEdge (a, 2, mid, 1);
        const auto outWire = controller.connectEdge (mid, 2, b, 1);
        const auto sideWire = controller.connectEdge (mid, 2, extra, 1);
        const auto edgesBefore = (int) graph.getAllEdges().size();

        const auto bridged = controller.dissolveNode (mid, a, 2, b, 1);
        expect (bridged != invalidEdgeId, "the dissolve should succeed");
        expect (! graph.containsNode (mid), "the node should be gone");
        expect (graph.containsEdge (bridged), "the bridging wire should exist");
        expect (! graph.containsEdge (inWire) && ! graph.containsEdge (outWire) && ! graph.containsEdge (sideWire),
                "every wire on the node should be gone");

        controller.undo (44100.0, 512);
        expect (graph.containsNode (mid), "one undo should restore the node");
        expect (! graph.containsEdge (bridged), "one undo should remove the bridging wire");
        expect (graph.containsEdge (inWire) && graph.containsEdge (outWire) && graph.containsEdge (sideWire),
                "one undo should restore every wire on the node");
        expectEquals ((int) graph.getAllEdges().size(), edgesBefore, "one undo should restore the edge count");

        controller.redo (44100.0, 512);
        expect (! graph.containsNode (mid), "redo should remove the node again");
        expect (graph.containsEdge (bridged), "redo should restore the bridging wire");
    }

    void runMoveNodesUndoTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, { 1.0f, 2.0f });
        const auto b = controller.addNode (NodeKind::Gain, { 3.0f, 4.0f });
        const auto c = controller.addNode (NodeKind::Gain, { 5.0f, 6.0f });
        const auto& graph = controller.getGraphModel();
        const auto* liveBefore = graph.getLiveProcessor (a);

        controller.moveNodes ({ { a, { 10.0f, 20.0f } }, { b, { 30.0f, 40.0f } } });
        expectEquals (graph.getNodeDescriptor (a)->canvasPosition.x, 10.0f, "every node should move");
        expectEquals (graph.getNodeDescriptor (b)->canvasPosition.y, 40.0f, "every node should move");

        controller.undo (44100.0, 512);
        expectEquals (graph.getNodeDescriptor (a)->canvasPosition.x, 1.0f, "one undo should restore the first node");
        expectEquals (graph.getNodeDescriptor (b)->canvasPosition.y, 4.0f, "one undo should restore the second node");
        expect (graph.containsNode (c), "one undo should stop at the move, not reach the addNode");
        expect (graph.getLiveProcessor (a) == liveBefore, "undoing a move must not rebuild the graph");

        controller.redo (44100.0, 512);
        expectEquals (graph.getNodeDescriptor (a)->canvasPosition.x, 10.0f, "redo should move the first node again");
        expectEquals (graph.getNodeDescriptor (b)->canvasPosition.x, 30.0f, "redo should move the second node again");
    }

    void runUndoParamKeepsLiveProcessorTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});

        const auto paramValue = [&controller, gain]
        {
            return controller.getGraphModel().getNodeDescriptor (gain)->params[0].defaultValue;
        };

        const auto paramId = controller.getGraphModel().getNodeDescriptor (gain)->params[0].id;
        const auto range = controller.getGraphModel().getNodeDescriptor (gain)->params[0].range;
        const auto oldValue = paramValue();
        const auto newValue = oldValue > range.getStart() + 0.5f * range.getLength() ? range.getStart() : range.getEnd();

        controller.setParam (gain, paramId, newValue);
        expectWithinAbsoluteError (paramValue(), newValue, 1.0e-4f, "setParam should take effect");

        const auto* liveBefore = controller.getGraphModel().getLiveProcessor (gain);
        expect (liveBefore != nullptr, "the Gain node should have a live processor");

        controller.undo (44100.0, 512);
        expect (controller.getGraphModel().getLiveProcessor (gain) == liveBefore,
                "undoing a param change must not rebuild the live processor");
        expectWithinAbsoluteError (paramValue(), oldValue, 1.0e-4f, "undo should restore the old value");

        controller.redo (44100.0, 512);
        expect (controller.getGraphModel().getLiveProcessor (gain) == liveBefore,
                "redoing a param change must not rebuild the live processor");
        expectWithinAbsoluteError (paramValue(), newValue, 1.0e-4f, "redo should restore the new value");
    }

    void runUndoEdgeFastPathTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto c = controller.addNode (NodeKind::Gain, {});
        const auto edge = controller.connectEdge (a, 2, b, 1);
        expect (edge != invalidEdgeId, "connect should succeed");

        const auto* liveA = controller.getGraphModel().getLiveProcessor (a);
        const auto* liveC = controller.getGraphModel().getLiveProcessor (c);
        expect (liveA != nullptr && liveC != nullptr, "native nodes should have live processors");

        controller.undo (44100.0, 512);
        expect (! controller.getGraphModel().containsEdge (edge), "undo should remove the edge");
        expect (controller.getGraphModel().getLiveProcessor (a) == liveA
                    && controller.getGraphModel().getLiveProcessor (c) == liveC,
                "undoing a wire must not rebuild any live processor");

        controller.redo (44100.0, 512);
        expect (controller.getGraphModel().containsEdge (edge), "redo should restore the edge with the same id");
        expectEquals (controller.getGraphModel().getEdge (edge)->toNode, b, "redone edge keeps its endpoints");
        expect (controller.getGraphModel().getLiveProcessor (a) == liveA
                    && controller.getGraphModel().getLiveProcessor (c) == liveC,
                "redoing a wire must not rebuild any live processor");
    }

    void runUndoNodeAddFastPathTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto* liveA = controller.getGraphModel().getLiveProcessor (a);

        controller.undo (44100.0, 512);
        expect (! controller.getGraphModel().containsNode (b), "undo should remove the added node");
        expect (controller.getGraphModel().getLiveProcessor (a) == liveA,
                "undoing a node addition must not rebuild other live processors");

        controller.redo (44100.0, 512);
        expect (controller.getGraphModel().containsNode (b), "redo should restore the node with the same id");
        expect (controller.getGraphModel().getLiveProcessor (b) != nullptr, "the restored node should be live");
        expect (controller.getGraphModel().getLiveProcessor (a) == liveA,
                "redoing a node addition must not rebuild other live processors");
    }

    void runUndoNodeRemoveFastPathTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        const auto c = controller.addNode (NodeKind::Gain, {});
        const auto edge = controller.connectEdge (a, 2, b, 1);
        const auto* liveC = controller.getGraphModel().getLiveProcessor (c);

        controller.removeNode (b);
        expect (! controller.getGraphModel().containsNode (b) && ! controller.getGraphModel().containsEdge (edge),
                "removeNode should drop the node and its edge");

        controller.undo (44100.0, 512);
        expect (controller.getGraphModel().containsNode (b), "undo should restore the node");
        expect (controller.getGraphModel().containsEdge (edge), "undo should restore the node's edge");
        expect (controller.getGraphModel().getLiveProcessor (c) == liveC,
                "undoing a node removal must not rebuild other live processors");

        controller.redo (44100.0, 512);
        expect (! controller.getGraphModel().containsNode (b) && ! controller.getGraphModel().containsEdge (edge),
                "redo should remove the node and its edge again");
        expect (controller.getGraphModel().getLiveProcessor (c) == liveC,
                "redoing a node removal must not rebuild other live processors");
    }

    // A full rebuild can give the new processor the old one's address, so
    // the per-node delta tests mark the live processor first: a fresh one
    // always starts realtime.
    static juce::AudioProcessor* markLive (juce::AudioProcessor* p)
    {
        if (p != nullptr)
            p->setNonRealtime (true);
        return p;
    }

    static bool stillLive (const juce::AudioProcessor* now, const juce::AudioProcessor* marked)
    {
        return now != nullptr && now == marked && now->isNonRealtime();
    }

    void runUndoEdgeAmountAndTempoDeltaTest()
    {
        ProjectController controller;
        const auto lfo = controller.addNode (NodeKind::Lfo, { 0.0f, 0.0f });
        const auto gain = controller.addNode (NodeKind::Gain, { 50.0f, 0.0f });
        const auto& graph = controller.getGraphModel();

        const auto gainParamId = graph.getNodeDescriptor (gain)->params[0].id;
        const auto controlPort = controller.setControlTarget (gain, gainParamId, true);
        expect (controlPort.has_value(), "setControlTarget should add a Control input port on Gain");
        if (! controlPort.has_value())
            return;

        const auto edgeId = controller.connectEdge (lfo, 1, gain, controlPort->id);
        expect (edgeId != invalidEdgeId, "the Control edge should connect");
        if (edgeId == invalidEdgeId)
            return;

        const auto amountBefore = graph.getEdge (edgeId)->amount;
        auto* liveLfo = markLive (graph.getLiveProcessor (lfo));
        auto* liveGain = markLive (graph.getLiveProcessor (gain));

        controller.setEdgeAmount (edgeId, 0.75f);
        controller.undo (44100.0, 512);
        expectWithinAbsoluteError (graph.getEdge (edgeId)->amount, amountBefore, 1.0e-6f, "undo should restore the amount");
        expect (stillLive (graph.getLiveProcessor (lfo), liveLfo) && stillLive (graph.getLiveProcessor (gain), liveGain),
                "undoing an edge amount must keep every processor");

        controller.redo (44100.0, 512);
        expectWithinAbsoluteError (graph.getEdge (edgeId)->amount, 0.75f, 1.0e-6f, "redo should restore the new amount");

        const auto tempoBefore = controller.getTempo();
        controller.setTempo (tempoBefore + 20.0);
        controller.undo (44100.0, 512);
        expectWithinAbsoluteError (controller.getTempo(), tempoBefore, 1.0e-9, "undo should restore the tempo");
        expect (stillLive (graph.getLiveProcessor (lfo), liveLfo) && stillLive (graph.getLiveProcessor (gain), liveGain),
                "undoing a tempo change must keep every processor");

        controller.redo (44100.0, 512);
        expectWithinAbsoluteError (controller.getTempo(), tempoBefore + 20.0, 1.0e-9, "redo should restore the new tempo");
    }

    void runSampleDecodeCacheTest()
    {
        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.5f, 44100.0);

        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Sampler, {});
        const auto b = controller.addNode (NodeKind::Sampler, {});

        expect (controller.loadSample (a, wav.file), "the first load should succeed");
        expect (controller.loadSample (b, wav.file), "the second load should succeed");
        expectEquals (controller.getSampleDecodeCount(), 1, "the same file should decode once");
        expect (controller.isSamplePathDecodeCached (wav.file.getFullPathName()), "the decode should be cached");

        // A different length changes the file's size, so the cache can't
        // serve the old decode whatever the clock resolution.
        expect (wav.file.deleteFile(), "the fixture should delete");
        writeConstantWavFile (wav.file, 0.25f, 44100.0, 8820);

        expect (controller.loadSample (a, wav.file), "loading the edited file should succeed");
        expectEquals (controller.getSampleDecodeCount(), 2, "an edited file should decode again");
    }

    void runUndoDeltaFallbackTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto& graph = controller.getGraphModel();
        const auto portsBefore = graph.getNodeDescriptor (gain)->ports.size();
        const auto paramId = graph.getNodeDescriptor (gain)->params[0].id;

        // A new port is outside what the delta applies.
        expect (controller.setControlTarget (gain, paramId, true).has_value(), "setControlTarget should add a port");
        expectEquals (graph.getNodeDescriptor (gain)->ports.size(), portsBefore + 1, "the Control port should exist");

        controller.undo (44100.0, 512);
        expectEquals (graph.getNodeDescriptor (gain)->ports.size(), portsBefore, "undo should remove the Control port");
        expect (graph.getLiveProcessor (gain) != nullptr, "the full rebuild should leave a live processor");

        controller.redo (44100.0, 512);
        expectEquals (graph.getNodeDescriptor (gain)->ports.size(), portsBefore + 1, "redo should bring the port back");
    }

    // Every live connection as comparable text, hidden nodes included.
    static std::set<juce::String> connectionSet (const GraphModel& model)
    {
        std::set<juce::String> set;
        for (const auto& c : model.getAudioProcessorGraph().getConnections())
            set.insert (juce::String (c.source.nodeID.uid) + ":" + juce::String (c.source.channelIndex) + ">"
                        + juce::String (c.destination.nodeID.uid) + ":" + juce::String (c.destination.channelIndex));
        return set;
    }

    // What a full load of the controller's own project builds. The partial
    // rebuild must land on exactly this graph.
    bool matchesFullLoad (const ProjectController& controller)
    {
        ProjectState state;
        if (! state.fromXmlString (controller.dumpProjectXml()))
            return false;
        GraphModel fresh;
        state.loadInto (fresh);

        const auto& live = controller.getGraphModel();
        if (live.getAllNodes().size() != fresh.getAllNodes().size() || live.getAllEdges().size() != fresh.getAllEdges().size())
            return false;
        for (const auto& [id, desc] : fresh.getAllNodes())
        {
            const auto* mine = live.getNodeDescriptor (id);
            if (mine == nullptr || ! ProjectState::nodeDescriptorToValueTree (*mine)
                                         .isEquivalentTo (ProjectState::nodeDescriptorToValueTree (desc)))
                return false;
        }
        return connectionSet (live) == connectionSet (fresh);
    }

    void runUndoPartialRebuildTest()
    {
        ProjectController controller;
        const auto osc = controller.addNode (NodeKind::Oscillator, { 0.0f, 0.0f });
        const auto gain = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });
        const auto filter = controller.addNode (NodeKind::Filter, { 400.0f, 0.0f });
        const auto bystander = controller.addNode (NodeKind::Reverb, { 0.0f, 300.0f });
        const auto& graph = controller.getGraphModel();
        expect (controller.connectEdge (osc, 2, gain, 1) != invalidEdgeId);
        expect (controller.connectEdge (gain, 2, filter, 1) != invalidEdgeId);

        auto* liveOsc = markLive (graph.getLiveProcessor (osc));
        auto* liveFilter = markLive (graph.getLiveProcessor (filter));
        auto* liveBystander = markLive (graph.getLiveProcessor (bystander));
        const auto othersLive = [&]
        {
            return stillLive (graph.getLiveProcessor (osc), liveOsc) && stillLive (graph.getLiveProcessor (filter), liveFilter)
                   && stillLive (graph.getLiveProcessor (bystander), liveBystander);
        };

        // A port change: only the Gain may be rebuilt.
        const auto paramId = graph.getNodeDescriptor (gain)->params[0].id;
        expect (controller.setControlTarget (gain, paramId, true).has_value());
        controller.undo (44100.0, 512);
        expect (othersLive(), "undoing a port change keeps every other processor");
        expect (matchesFullLoad (controller), "and lands on the graph a full load builds");
        controller.redo (44100.0, 512);
        expect (othersLive());
        expect (matchesFullLoad (controller));
        auto* liveGain = markLive (graph.getLiveProcessor (gain));

        // Grouping: members move in place, the boundary is rebuilt alone.
        const auto group = controller.createGroup ({ osc, gain }, "Group");
        expect (group != invalidNodeId);
        expect (matchesFullLoad (controller));
        controller.undo (44100.0, 512);
        expect (othersLive() && stillLive (graph.getLiveProcessor (gain), liveGain), "undoing a group keeps its members' processors");
        expect (graph.getNodeDescriptor (group) == nullptr);
        expect (matchesFullLoad (controller));
        controller.redo (44100.0, 512);
        expect (othersLive() && stillLive (graph.getLiveProcessor (gain), liveGain), "redoing it keeps them too");
        expect (graph.getNodeDescriptor (osc)->parentGroupId == group);
        expect (matchesFullLoad (controller), "the group's boundary is wired as a full load wires it");

        // Back past the group and the port change.
        controller.undo (44100.0, 512);
        controller.undo (44100.0, 512);
        expect (othersLive());
        expect (matchesFullLoad (controller));
    }

    // addMixerInput mirrors addMidiSwitchInput's own test shape: grow to
    // the cap, prove the cap holds, check persistence, check undo is its
    // own step - plus the id/naming scheme that's specific to Mixer (dense,
    // positional: input N is port id 2N-1/Level id N/Mute id
    // muteParamBase+N, unlike MidiSwitch's lowest-free-id reuse).
    void runMixerAddInputTest()
    {
        ProjectController controller;
        const auto mixer = controller.addNode (NodeKind::Mixer, {});

        expect (controller.addMixerInput (mixer), "adding a third input should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (mixer);
        expectEquals (desc->ports.size(), (size_t) 4, "2 original inputs + 1 output + the new input");
        expectEquals (desc->params.size(), (size_t) 9, "2 original Level + Mute + Rec triples + the new triple");

        const auto& newPort = desc->ports.back();
        expect (newPort.kind == PortKind::Audio && newPort.direction == PortDirection::In,
               "the grown port should itself be an Audio In");
        expectEquals ((int) newPort.id, 5, "input 3's port id should be 2*3-1 = 5");
        expect (newPort.name == "Audio In 3", "the new input's display name should be sequential");

        const auto newLevelIt = std::find_if (desc->params.begin(), desc->params.end(),
                                              [] (const ParamDescriptor& p) { return p.id == 3; });
        expect (newLevelIt != desc->params.end() && newLevelIt->name == "Level 3", "the new Level param should take id 3");
        const auto newMuteIt = std::find_if (desc->params.begin(), desc->params.end(),
                                             [] (const ParamDescriptor& p) { return p.id == MixerProcessor::muteParamBase + 3; });
        expect (newMuteIt != desc->params.end() && newMuteIt->name == "Mute 3",
               "the new Mute param should take id muteParamBase+3");

        // Fill to the cap, then prove the cap actually holds.
        for (int i = 4; i <= MixerProcessor::maxInputs; ++i)
            expect (controller.addMixerInput (mixer), "growing to input " + juce::String (i) + " should succeed");

        auto countAudioIn = [] (const NodeDescriptor& d)
        {
            return (int) std::count_if (d.ports.begin(), d.ports.end(), [] (const PortDescriptor& p)
            { return p.kind == PortKind::Audio && p.direction == PortDirection::In; });
        };
        expectEquals (countAudioIn (*controller.getGraphModel().getNodeDescriptor (mixer)),
                      MixerProcessor::maxInputs, "should reach exactly 16 inputs");
        expect (! controller.addMixerInput (mixer), "a 17th input must be refused");
        expectEquals (countAudioIn (*controller.getGraphModel().getNodeDescriptor (mixer)),
                      MixerProcessor::maxInputs, "a refused add must not have changed anything");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (countAudioIn (*fromTree.getNodeDescriptor (mixer)), MixerProcessor::maxInputs,
                      "every grown input must be persisted in the tree too");

        // Adding an input is its own standalone user gesture, so it's its
        // own undo step - unlike the old auto-grow, which folded into
        // whichever connect() triggered it.
        controller.undo (44100.0, 512);
        expectEquals (countAudioIn (*controller.getGraphModel().getNodeDescriptor (mixer)),
                      MixerProcessor::maxInputs - 1, "one undo should remove exactly one input");
    }

    // The interesting case: unlike MidiSwitch's own removal (ids permanent,
    // only display names shift), a Mixer input's port id/Level id/Mute id
    // AND its live channel pair are all derived from cumulative port-array
    // POSITION - so removing anything but the last input fully renumbers
    // every survivor after it. Proves both an ordinary audio edge AND a
    // Level's own Control "mod" edge survive a removal that renumbers their
    // shared input, re-pointed at the new id rather than dropped.
    void runMixerRemoveInputTest()
    {
        ProjectController controller;
        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        expect (controller.addMixerInput (mixer), "third input (port id 5, Level id 3, Mute id muteParamBase+3)");

        const auto gainA = controller.addNode (NodeKind::Gain, {});
        const auto gainC = controller.addNode (NodeKind::Gain, {});
        const auto macro = controller.addNode (NodeKind::Macro, {});   // one Control Out at port id 1

        // Wire audio into inputs 1 and 3 (input 2 stays empty), and wire a
        // Control edge into input 2's own Level "mod" port - removing input
        // 2 must renumber input 3 (audio edge re-pointed) while dropping
        // input 2's own now-orphaned mod edge outright.
        const auto edgeIn1 = controller.connectEdge (gainA, 2, mixer, 1);
        const auto edgeIn3 = controller.connectEdge (gainC, 2, mixer, 5);
        expect (edgeIn1 != invalidEdgeId && edgeIn3 != invalidEdgeId, "wiring audio into inputs 1 and 3 should succeed");

        const auto modPort = controller.setControlTarget (mixer, 2, true);   // Level 2's own mod port
        expect (modPort.has_value(), "enabling modulation on Level 2 should succeed");
        const auto edgeMod = controller.connectEdge (macro, 1, mixer, modPort->id);
        expect (edgeMod != invalidEdgeId, "wiring the Macro's Control Out into Level 2's mod port should succeed");

        expect (controller.removeMixerInput (mixer, 3), "removing input 2 (port id 3) should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (mixer);
        auto countAudioIn = [] (const NodeDescriptor& d)
        {
            return (int) std::count_if (d.ports.begin(), d.ports.end(), [] (const PortDescriptor& p)
            { return p.kind == PortKind::Audio && p.direction == PortDirection::In; });
        };
        expectEquals (countAudioIn (*desc), 2, "should be down to 2 inputs");
        expectEquals (desc->params.size(), (size_t) 6, "back down to 2 Level + 2 Mute + 2 Rec params");

        // Input 1 (id 1, untouched - before the removed index) keeps both
        // its id and its name.
        const auto port1 = std::find_if (desc->ports.begin(), desc->ports.end(),
                                         [] (const PortDescriptor& p)
                                         { return p.kind == PortKind::Audio && p.direction == PortDirection::In && p.id == 1; });
        expect (port1 != desc->ports.end() && port1->name == "Audio In 1", "input 1 keeps both its id and its name");

        // The old input 3 (port id 5, Level id 3) must have renumbered DOWN
        // to input 2 (port id 3, Level id 2) - both id AND name shift, the
        // opposite of MidiSwitch's own removal.
        const auto survivorPort = std::find_if (desc->ports.begin(), desc->ports.end(),
                                                [] (const PortDescriptor& p)
                                                { return p.kind == PortKind::Audio && p.direction == PortDirection::In && p.id == 3; });
        expect (survivorPort != desc->ports.end(), "the survivor's port id must renumber to 3 (2*2-1)");
        expect (survivorPort->name == "Audio In 2", "the survivor's port name must renumber to \"Audio In 2\"");
        expect (std::find_if (desc->ports.begin(), desc->ports.end(),
                              [] (const PortDescriptor& p) { return p.id == 5 && p.kind == PortKind::Audio; })
                == desc->ports.end(), "the old port id 5 must no longer exist");

        const auto survivorLevel = std::find_if (desc->params.begin(), desc->params.end(),
                                                  [] (const ParamDescriptor& p) { return p.id == 2; });
        expect (survivorLevel != desc->params.end() && survivorLevel->name == "Level 2",
               "the survivor's Level param must renumber from id 3 to id 2");
        const auto survivorMute = std::find_if (desc->params.begin(), desc->params.end(),
                                                 [] (const ParamDescriptor& p) { return p.id == MixerProcessor::muteParamBase + 2; });
        expect (survivorMute != desc->params.end() && survivorMute->name == "Mute 2",
               "the survivor's Mute param must renumber from muteParamBase+3 to muteParamBase+2");

        // The audio edge into the survivor must have been RE-POINTED at its
        // new port id (3), not dropped - the whole point of a full renumber
        // over MidiSwitch's simpler "only display names shift" scheme.
        expect (controller.getGraphModel().containsEdge (edgeIn3), "the survivor's audio edge must still exist");
        const auto* survivorEdge = controller.getGraphModel().getEdge (edgeIn3);
        expect (survivorEdge != nullptr && survivorEdge->toPort == 3,
               "the survivor's audio edge must be re-pointed at the new port id 3, not left at the old id 5");
        expect (controller.getGraphModel().containsEdge (edgeIn1), "input 1's own unrelated edge must be untouched");

        // The removed input's own mod edge must be dropped outright, not
        // re-pointed at anything.
        expect (! controller.getGraphModel().containsEdge (edgeMod),
               "the removed input's own Control mod edge must be dropped");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloaded = fromTree.getNodeDescriptor (mixer);
        expectEquals (countAudioIn (*reloaded), 2, "the removal and renumber must be persisted in the tree too");
        expect (fromTree.containsEdge (edgeIn3), "the re-pointed edge must be persisted in the tree too");
        const auto* reloadedEdge = fromTree.getEdge (edgeIn3);
        expect (reloadedEdge != nullptr && reloadedEdge->toPort == 3,
               "the re-pointed edge's new toPort must be persisted, not the stale old one");
        expect (! fromTree.containsEdge (edgeMod), "the dropped mod edge must be gone from the tree too");

        // Down to the floor: a Mixer always keeps at least
        // MixerProcessor::minInputs (2) inputs.
        expect (! controller.removeMixerInput (mixer, 1), "removing below the 2-input floor must be refused");
        expectEquals (countAudioIn (*controller.getGraphModel().getNodeDescriptor (mixer)), 2,
                      "a refused removal must not have changed anything");

        expect (! controller.removeMixerInput (mixer, 99), "an unknown port id must be refused");
        expect (! controller.removeMixerInput (gainA, 1), "a non-Mixer node must be refused");
    }

    // addMidiSwitchInput mirrors addMacroKnob's own test shape: grow to the
    // cap, prove the cap holds, check persistence, check undo is its own
    // step. The id-reuse assertions below are the behavior that's actually
    // NEW relative to the old auto-grow logic (which counted the fixed
    // "MIDI Out" port's id against the 8-slot cap and could silently mint an
    // 8th input with no working live node - see GraphModel::
    // addMidiSwitchInput's own doc comment).
    void runMidiSwitchAddInputTest()
    {
        ProjectController controller;
        const auto midiSwitch = controller.addNode (NodeKind::MidiSwitch, {});

        expect (controller.addMidiSwitchInput (midiSwitch), "adding a third input should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (midiSwitch);
        expectEquals (desc->ports.size(), (size_t) 5, "2 original Midi-Ins + 1 Midi-Out + Trigger In + the new input");
        expectEquals (countMidiInPorts (*desc), 3, "should now have 3 Midi-Ins");

        const auto& newPort = desc->ports.back();
        expect (newPort.kind == PortKind::Midi && newPort.direction == PortDirection::In,
               "the grown port should itself be a Midi-In");
        expectEquals ((int) newPort.id, 3,
                      "the new input reuses id 3 - free among Midi-In ports even though the fixed "
                      "MIDI Out port already has that same numeric id (see the doc comment for why "
                      "that's safe and deliberate)");
        expect (newPort.name == "MIDI In 3", "the new input's display name should be sequential");

        // Fill to the cap, then prove the cap actually holds.
        for (int i = 4; i <= MidiSwitchState::maxInputs; ++i)
            expect (controller.addMidiSwitchInput (midiSwitch), "growing to input " + juce::String (i) + " should succeed");

        expectEquals (countMidiInPorts (*controller.getGraphModel().getNodeDescriptor (midiSwitch)),
                      MidiSwitchState::maxInputs, "should reach exactly 8 inputs");
        expect (! controller.addMidiSwitchInput (midiSwitch), "a 9th input must be refused");
        expectEquals (countMidiInPorts (*controller.getGraphModel().getNodeDescriptor (midiSwitch)),
                      MidiSwitchState::maxInputs, "a refused add must not have changed anything");

        // Every input's id landed inside [1, maxInputs] - the old
        // maxPortId+1-based growth could push the 8th input's id to 9
        // (colliding with nothing, but overflowing MidiSwitchState::
        // inputSlots' own bounds check, so it silently never got a working
        // live node at all).
        for (const auto& p : controller.getGraphModel().getNodeDescriptor (midiSwitch)->ports)
            if (isSwitchableMidiSwitchInputPort (p))
                expect (p.id >= 1 && p.id <= (PortId) MidiSwitchState::maxInputs,
                       "every Midi-In port's id must stay within the live slot array's bounds");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (countMidiInPorts (*fromTree.getNodeDescriptor (midiSwitch)), MidiSwitchState::maxInputs,
                      "every grown input must be persisted in the tree too");

        // Adding an input is its own standalone user gesture, so it's its
        // own undo step - unlike the old auto-grow, which folded into
        // whichever connect() triggered it.
        controller.undo (44100.0, 512);
        expectEquals (countMidiInPorts (*controller.getGraphModel().getNodeDescriptor (midiSwitch)),
                      MidiSwitchState::maxInputs - 1, "one undo should remove exactly one input");
    }

    void runMidiSwitchRemoveInputTest()
    {
        ProjectController controller;
        const auto midiSwitch = controller.addNode (NodeKind::MidiSwitch, {});
        expect (controller.addMidiSwitchInput (midiSwitch), "third input (id 3, \"MIDI In 3\")");

        // Wire a source into input 2, and author Rotation/Weights entries
        // referencing all three inputs, so removing input 2 has to clean up
        // all three kinds of reference to it at once.
        const auto source = controller.addNode (NodeKind::PianoRoll, {});
        const auto edge = controller.connectEdge (source, 1, midiSwitch, 2);
        expect (edge != invalidEdgeId, "wiring into input 2 should succeed");

        controller.setMidiSwitchState (midiSwitch, MidiSwitchMode::Sequence, 4, 1,
                                       { { 1, 2 }, { 2, 3 } },
                                       { { 1, 0.5f }, { 2, 0.5f }, { 3, 1.0f } });

        expect (controller.removeMidiSwitchInput (midiSwitch, 2), "removing input 2 should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (midiSwitch);
        expectEquals (countMidiInPorts (*desc), 2, "should be down to 2 inputs");
        expect (! controller.getGraphModel().containsEdge (edge),
               "the edge wired into the removed input must be dropped");

        // Ids are NOT renumbered (unlike Macro's knobs) - the surviving
        // third input keeps id 3 - but its DISPLAY NAME renumbers to stay
        // gapless, same as input 1's own (unchanged) name.
        const PortDescriptor* in1 = nullptr;
        const PortDescriptor* survivor = nullptr;
        for (const auto& p : desc->ports)
        {
            if (p.kind != PortKind::Midi || p.direction != PortDirection::In)
                continue;
            if (p.id == 1) in1 = &p;
            if (p.id == 3) survivor = &p;
        }
        expect (in1 != nullptr && in1->name == "MIDI In 1", "input 1 keeps both its id and its name");
        expect (survivor != nullptr, "the third input's id (3) must be UNCHANGED by removal - no live node rebuild needed");
        expect (survivor->name == "MIDI In 2", "but its DISPLAY NAME renumbers to close the gap left by the removed input");

        // Rotation/weight entries referencing the removed input (id 2) must
        // be pruned - not just cosmetic, see GraphModel::removeMidiSwitchInput's
        // own doc comment for why a stale entry is a live-audio correctness bug.
        expectEquals (desc->midiSwitchRotation.size(), (size_t) 1, "the Rotation step referencing input 2 must be pruned");
        expect (desc->midiSwitchRotation[0].inputPort == 1, "only the step for the surviving input 1 remains");
        expectEquals (desc->midiSwitchWeights.size(), (size_t) 2, "the weight entry for input 2 must be pruned");
        expect (std::find_if (desc->midiSwitchWeights.begin(), desc->midiSwitchWeights.end(),
                              [] (const auto& w) { return w.inputPort == 2; }) == desc->midiSwitchWeights.end(),
               "no surviving weight entry should reference the removed input");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloaded = fromTree.getNodeDescriptor (midiSwitch);
        expectEquals (countMidiInPorts (*reloaded), 2, "the removal must be persisted in the tree too");
        expectEquals (reloaded->midiSwitchRotation.size(), (size_t) 1, "the pruned Rotation must be persisted too");
        expectEquals (reloaded->midiSwitchWeights.size(), (size_t) 2, "the pruned Weights must be persisted too");
        expect (! fromTree.containsEdge (edge), "the dropped edge must be gone from the tree too");

        // Down to the floor: a MIDI Clips node may drop to a single input,
        // but always keeps at least MidiSwitchState::minInputs (1).
        expect (controller.removeMidiSwitchInput (midiSwitch, 3), "removing down to a single input should succeed");
        expectEquals (countMidiInPorts (*controller.getGraphModel().getNodeDescriptor (midiSwitch)), 1,
                      "one input should remain");
        expect (! controller.removeMidiSwitchInput (midiSwitch, 1), "removing below the 1-input floor must be refused");
        expectEquals (countMidiInPorts (*controller.getGraphModel().getNodeDescriptor (midiSwitch)), 1,
                      "a refused removal must not have changed anything");

        expect (! controller.removeMidiSwitchInput (midiSwitch, 99), "an unknown port id must be refused");
        expect (! controller.removeMidiSwitchInput (source, 1), "a non-MidiSwitch node must be refused");
    }

    void runDuplicateNodeTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, { 10.0f, 20.0f });
        controller.setParam (gain, 1, 0.4f); // Gain's default is 0.8 (see buildDescriptor) - deliberately non-default

        const auto copy = controller.duplicateNode (gain, { 30.0f, 5.0f }, 44100.0, 512);

        expect (copy != invalidNodeId, "duplicating an existing node should succeed");
        expect (copy != gain, "the duplicate must get its own id");

        const auto* copyDesc = controller.getGraphModel().getNodeDescriptor (copy);
        expect (copyDesc != nullptr, "the duplicate should exist in GraphModel");
        expectEquals (copyDesc->canvasPosition.x, 40.0f, "the duplicate's position should be offset from the source");
        expectEquals (copyDesc->canvasPosition.y, 25.0f, "the duplicate's position should be offset from the source");
        expectEquals (copyDesc->params[0].defaultValue, 0.4f, "the duplicate should carry over the source's current param value");

        const auto* sourceDesc = controller.getGraphModel().getNodeDescriptor (gain);
        expectEquals (sourceDesc->canvasPosition.x, 10.0f, "the source node must be left untouched");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* treeCopyDesc = fromTree.getNodeDescriptor (copy);
        expect (treeCopyDesc != nullptr, "the duplicate must also be mirrored into the tree");
        expectEquals (treeCopyDesc->params[0].defaultValue, 0.4f, "the tree's copy of the duplicate should match GraphModel");

        expect (controller.canUndo(), "duplicating should be undoable");
        controller.undo (44100.0, 512);
        expect (! controller.getGraphModel().containsNode (copy), "a single undo() should remove the whole duplicate");
        expect (controller.getGraphModel().containsNode (gain), "undo should not touch the original node");
    }

    void runDuplicateSamplerNodeTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.5f, sampleRate);

        ProjectController controller;
        const auto sampler = controller.addNode (NodeKind::Sampler, {});
        expect (controller.loadSample (sampler, wav.file), "loading the fixture WAV should succeed: " + controller.getLastSampleError());

        // Fast, near-instant envelope (1ms) so a couple of blocks after
        // note-on are already at the source's settled level - same
        // rationale SamplerProcessorTests.cpp's runTriggerAndReleaseTest()
        // uses.
        controller.setParam (sampler, SamplerProcessor::attackParamId, 1.0f);
        controller.setParam (sampler, SamplerProcessor::loopParamId, 1.0f);

        const auto copy = controller.duplicateNode (sampler, { 20.0f, 0.0f }, sampleRate, blockSize);
        expect (copy != invalidNodeId, "duplicating a Sampler node should succeed");
        if (copy == invalidNodeId)
            return;

        const auto* copyDesc = controller.getGraphModel().getNodeDescriptor (copy);
        expect (copyDesc != nullptr);
        if (copyDesc == nullptr)
            return;
        expectEquals (copyDesc->samplePath, wav.file.getFullPathName(), "the duplicate should carry over the source's sample path");
        expectWithinAbsoluteError (copyDesc->params[0].defaultValue, -2.0f, 1.0e-6f, "Gain should still carry its own current value");

        auto* liveCopy = controller.getGraphModel().getLiveProcessor (copy);
        expect (liveCopy != nullptr, "the duplicate should have its own live SamplerProcessor");
        if (liveCopy == nullptr)
            return;

        liveCopy->prepareToPlay (sampleRate, blockSize);
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 127), 0);

        buffer.clear();
        liveCopy->processBlock (buffer, midi);
        midi.clear();

        for (int i = 0; i < 5; ++i)
        {
            buffer.clear();
            liveCopy->processBlock (buffer, midi);
        }

        expect (buffer.getMagnitude (0, blockSize) > 0.1f,
               "the duplicate's own live processor should actually play back the re-decoded sample, not silence");
        liveCopy->releaseResources();
    }

    // Resampler node design: drives a REAL ResamplerCaptureProcessor
    // through a real Snap = Off capture (bypassing the live
    // AudioProcessorGraph's own scheduling, same "call processBlock
    // directly on a processor obtained via getLiveProcessor" precedent
    // runDuplicateSamplerNodeTest above already establishes - only the
    // playhead needs manual wiring here, via a standalone TransportState,
    // since AudioProcessorGraph only ever calls AudioProcessor::
    // setPlayHead() from inside its OWN processBlock(), never at addNode()
    // time), then lets ProjectController::stop() drain it into a REAL WAV
    // file on disk. Everything downstream - the section descriptor, its
    // save/load round trip, and Convert to Sampler's Start-fraction math -
    // is then checked against that one real capture.
    void runResamplerCaptureConvertAndPersistenceTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempProjectFileWithRecordings tempFile;

        ProjectController controller;
        expect (controller.saveProjectToFile (tempFile.file),
               "an initial save fixes recordingsFolderForCurrentProject() to a temp sibling folder");

        const auto resamplerId = controller.addNode (NodeKind::Resampler, {});
        auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (controller.getGraphModel().getLiveProcessor (resamplerId));
        expect (capture != nullptr, "a Resampler node should have a live capture processor");
        if (capture == nullptr)
            return;

        TransportState fakePlayHead;
        fakePlayHead.setSampleRate (sampleRate);
        fakePlayHead.play();
        capture->setPlayHead (&fakePlayHead);
        capture->prepareToPlay (sampleRate, blockSize);

        controller.setParam (resamplerId, ResamplerCaptureProcessor::lengthParamId, 0.0f);   // Free - one open-ended segment, no cutting
        controller.setParam (resamplerId, ResamplerPlaybackProcessor::startOffsetParamId, 20.0f);   // +20ms, for the Convert math below
        controller.setParam (resamplerId, ResamplerPlaybackProcessor::playGainParamId, -6.0f);
        controller.setParam (resamplerId, ResamplerCaptureProcessor::armParamId, 1.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        for (int i = 0; i < 2; ++i)
        {
            buffer.clear();
            for (int ch = 0; ch < 2; ++ch)
                for (int s = 0; s < blockSize; ++s)
                    buffer.setSample (ch, s, 0.3f);
            capture->processBlock (buffer, midi);
        }

        controller.setParam (resamplerId, ResamplerCaptureProcessor::armParamId, 0.0f);   // disarm
        buffer.clear();
        capture->processBlock (buffer, midi);   // disarming ends the session on this block

        std::vector<NodeId> changedByStop;
        expect (controller.stop (&changedByStop),   // drains the completed capture into a real section - see ProjectController::stop()'s own comment
               "stop() reports the drained capture as a change");
        // The bridge patches exactly these nodes instead of refetching the graph.
        expect (changedByStop == std::vector<NodeId> { resamplerId },
               "stop() names the Resampler whose capture it drained, and nothing else");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (resamplerId);
        expect (desc != nullptr);
        if (desc == nullptr)
            return;

        expectEquals (desc->resamplerSections.size(), (size_t) 1, "the finished capture should have produced exactly one section");
        expectEquals (desc->resamplerSelectedSection, 0, "a freshly finalized capture should become the selected section");
        if (desc->resamplerSections.empty())
            return;

        const auto& section = desc->resamplerSections[0];
        const juce::File sectionFile (section.samplePath);
        expect (sectionFile.existsAsFile(), "the section's WAV file should really exist on disk: " + section.samplePath);
        expectWithinAbsoluteError (section.durationSeconds, (double) (2 * blockSize) / sampleRate, 1.0e-6,
                                   "duration should match exactly what was fed in");
        expectWithinAbsoluteError (section.startSeconds, 0.0, 1.0e-9,
                                   "the session's first segment starts at the head of its own session file");
        expectWithinAbsoluteError (section.preRollSeconds, 0.0, 1.0e-9,
                                   "arming before any audio had been through the node leaves no look-back to offer");

        // --- save/load round trip ---
        expect (controller.saveProjectToFile (tempFile.file), "saving with a real section should succeed");

        ProjectController loader;
        expect (loader.loadProjectFromFile (tempFile.file, sampleRate, blockSize), "loading should succeed");
        const auto* loadedDesc = loader.getGraphModel().getNodeDescriptor (resamplerId);
        expect (loadedDesc != nullptr, "the Resampler node should be restored under its original id");
        if (loadedDesc == nullptr)
            return;

        expectEquals (loadedDesc->resamplerSections.size(), (size_t) 1, "the section should survive a save/load round trip");
        if (! loadedDesc->resamplerSections.empty())
        {
            const auto& loadedSection = loadedDesc->resamplerSections[0];
            expectEquals (loadedSection.name, section.name, "name should round-trip");
            expectEquals (loadedSection.samplePath, section.samplePath, "samplePath should round-trip");
            expectWithinAbsoluteError (loadedSection.startSeconds, section.startSeconds, 1.0e-6, "startSeconds should round-trip");
            expectWithinAbsoluteError (loadedSection.lengthBeats, section.lengthBeats, 1.0e-6, "lengthBeats should round-trip");
            expectWithinAbsoluteError (loadedSection.nominalLengthBeats, section.nominalLengthBeats, 1.0e-6,
                                       "nominalLengthBeats should round-trip");
            expectWithinAbsoluteError (loadedSection.sourceBpm, section.sourceBpm, 1.0e-6, "sourceBpm should round-trip");
            expectWithinAbsoluteError (loadedSection.durationSeconds, section.durationSeconds, 1.0e-6, "durationSeconds should round-trip");
            expectWithinAbsoluteError (loadedSection.preRollSeconds, section.preRollSeconds, 1.0e-6, "preRollSeconds should round-trip");
        }
        expectEquals (loadedDesc->resamplerSelectedSection, 0, "the selection should round-trip too");

        // --- Convert to Sampler: Start fraction = (preRollSeconds + startOffsetSeconds) / durationSeconds ---
        const auto newSampler = controller.convertResamplerToSampler (resamplerId, false, { 40.0f, 0.0f }, sampleRate, blockSize);
        expect (newSampler != invalidNodeId, "Copy to Sampler should succeed with a real, selected section");
        if (newSampler == invalidNodeId)
            return;

        const auto* samplerDesc = controller.getGraphModel().getNodeDescriptor (newSampler);
        expect (samplerDesc != nullptr && samplerDesc->kind == NodeKind::Sampler);
        if (samplerDesc == nullptr)
            return;

        const auto expectedFraction = juce::jlimit (0.0, 1.0, (section.preRollSeconds + 0.02) / section.durationSeconds);
        for (const auto& p : samplerDesc->params)
        {
            if (p.id == SamplerProcessor::startParamId)
                expectWithinAbsoluteError ((double) p.defaultValue, expectedFraction, 1.0e-3,
                                           "Start should be (preRollSeconds + startOffsetSeconds) / durationSeconds");
            else if (p.id == SamplerProcessor::gainParamId)
                expectWithinAbsoluteError ((double) p.defaultValue, -6.0, 1.0e-3,
                                           "Gain should carry over Play Gain, both in dB");
            else if (p.id == SamplerProcessor::oneShotParamId)
                expect (p.defaultValue >= 0.5f, "OneShot should be forced on for a non-looping section");
        }

        expect (controller.getGraphModel().containsNode (resamplerId),
               "Copy to Sampler must leave the original Resampler node intact");
    }

    // Resampler node design: seeds a section directly via the bare-
    // ValueTree round trip (same technique runNoteLoadsDefaultsWhenPropertiesAbsentTest
    // uses in ProjectPersistenceTests.cpp) rather than a real capture, since
    // this test only needs SOME real file on disk to exercise the edge-
    // rewiring/node-removal logic, not the capture pipeline itself.
    NodeId seedResamplerWithSection (ProjectController& controller, const juce::File& sectionFile, juce::Point<float> position = {})
    {
        const auto id = controller.addNode (NodeKind::Resampler, position);
        auto* desc = const_cast<NodeDescriptor*> (controller.getGraphModel().getNodeDescriptor (id));
        jassert (desc != nullptr);
        ResamplerSection section;
        section.name = sectionFile.getFileNameWithoutExtension();
        section.samplePath = sectionFile.getFullPathName();
        section.durationSeconds = 1.0;
        section.preRollSeconds = 0.0;
        desc->resamplerSections.push_back (section);
        desc->resamplerSelectedSection = 0;
        return id;
    }

    // The storage half of the length-slicing model: an armed node cutting a
    // segment every bar produces ONE session WAV that every segment is a
    // range into, rather than a file per segment. Checked here rather than in
    // ResamplerProcessorTests because the processor only reports boundary
    // markers - opening, appending to and closing the session file is
    // ProjectController's half of the contract (see drainResamplerCaptures).
    void runResamplerLengthSlicingSessionTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempProjectFileWithRecordings tempFile;

        ProjectController controller;
        expect (controller.saveProjectToFile (tempFile.file), "an initial save fixes the recordings folder");

        const auto resamplerId = controller.addNode (NodeKind::Resampler, {});
        auto* capture = dynamic_cast<ResamplerCaptureProcessor*> (controller.getGraphModel().getLiveProcessor (resamplerId));
        expect (capture != nullptr);
        if (capture == nullptr)
            return;

        TransportState fakePlayHead;
        fakePlayHead.setSampleRate (sampleRate);
        fakePlayHead.setTempo (240.0);   // 1 beat == 11025 samples, so one bar == 44100
        fakePlayHead.play();
        capture->setPlayHead (&fakePlayHead);
        capture->prepareToPlay (sampleRate, blockSize);

        controller.setParam (resamplerId, ResamplerCaptureProcessor::lengthParamId, 1.0f);    // 1 Bar
        controller.setParam (resamplerId, ResamplerCaptureProcessor::armParamId, 1.0f);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;

        // Three bars and a bit: 3 * 44100 samples is ~259 blocks. Draining on
        // the same cadence the real 30Hz tick would, rather than only at the
        // end, so the append path is exercised the way it actually runs.
        for (int block = 0; block < 280; ++block)
        {
            buffer.clear();
            for (int ch = 0; ch < 2; ++ch)
                for (int sample = 0; sample < blockSize; ++sample)
                    buffer.setSample (ch, sample, 0.25f);
            capture->processBlock (buffer, midi);
            fakePlayHead.advance (blockSize);

            if (block % 3 == 0)
                controller.pollAllNodeState();   // the real 30Hz tick's own drain path
        }

        controller.pollAllNodeState();   // the real 30Hz tick's own drain path

        expect (capture->isCapturing(),
                "reaching a Length boundary must cut a segment and keep going, never end the session");
        expect (capture->isArmed(), "and must never turn Arm back off by itself");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (resamplerId);
        expect (desc != nullptr);
        if (desc == nullptr)
            return;

        expect (desc->resamplerSections.size() >= 2,
                "three bars of armed recording must have produced at least two segments");
        if (desc->resamplerSections.size() < 2)
            return;

        const auto sessionPath = desc->resamplerSections[0].samplePath;
        expect (juce::File (sessionPath).existsAsFile(), "the session WAV must really exist on disk: " + sessionPath);

        double previousStart = -1.0;
        for (const auto& section : desc->resamplerSections)
        {
            expectEquals (section.samplePath, sessionPath,
                          "every segment of one session must be a range into the SAME file");
            expect (section.startSeconds > previousStart,
                    "each segment must start later in the session file than the one before it");
            previousStart = section.startSeconds;
        }

        // What the node's waveform canvas is measured in: every segment of
        // this pass was being cut at 1 bar, the trailing partial included,
        // even though the partial's own lengthBeats is shorter than that.
        for (const auto& section : desc->resamplerSections)
            expectWithinAbsoluteError (section.nominalLengthBeats, 4.0, 1.0e-6,
                                       "every segment of a Length = 1 Bar pass was cut at 4 beats, "
                                       "whatever length it actually came out");

        // The second segment is a full bar (the first is the partial head
        // between arming at ppq 0 and... nothing, since arming before the
        // transport moved means segment 1 IS a full bar too - either way each
        // one after the first is exactly a bar).
        expectWithinAbsoluteError (desc->resamplerSections[1].durationSeconds, 1.0, 1.0e-3,
                                   "one bar at 240 BPM is exactly one second");

        // Export cuts the range back out rather than copying the session
        // file wholesale, which is what makes one-file-per-session usable.
        TempWavFile exported;
        expect (controller.exportResamplerSection (resamplerId, 1, exported.file),
                "exporting a segment should succeed");

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (exported.file));
        expect (reader != nullptr, "the exported file should be readable");
        if (reader == nullptr)
            return;

        const auto exportedSeconds = (double) reader->lengthInSamples / reader->sampleRate;
        expectWithinAbsoluteError (exportedSeconds, desc->resamplerSections[1].durationSeconds, 1.0e-3,
                                   "an exported segment must be its own length, not the whole session's");
        expect (juce::File (sessionPath).getSize() > exported.file.getSize(),
                "and must be genuinely smaller than the session file it was cut from");

        // The node's own waveform strip has to read the SEGMENT's range too,
        // not the whole session - drawn against the whole file every segment
        // of one pass would show the same picture, and the bar line, Start
        // Offset and playhead drawn over it are all positioned against what
        // decodeAndPublishResamplerSection published, which is exactly this
        // window.
        const auto& second = desc->resamplerSections[1];
        const auto waveform = controller.getResamplerSectionWaveform (resamplerId, 1, 128);
        expect (waveform.ok, "a recorded segment should have a readable waveform");
        expectWithinAbsoluteError (waveform.windowStartSeconds, second.startSeconds - second.preRollSeconds, 1.0e-3,
                                   "the waveform window must open at the segment's look-back head");
        expectWithinAbsoluteError (waveform.windowEndSeconds, second.startSeconds + second.durationSeconds, 1.0e-3,
                                   "and close at the segment's own end, not the session's");
        expect (waveform.durationSeconds > waveform.windowEndSeconds - waveform.windowStartSeconds,
                "the session file this segment was cut from must be longer than the segment itself");
    }

    void runResamplerConvertRewiringTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.5f, sampleRate);

        // --- Replace mode ---
        {
            ProjectController controller;
            const auto upstream = controller.addNode (NodeKind::Gain, { -100.0f, 0.0f });
            const auto downstream = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });
            const auto pianoRoll = controller.addNode (NodeKind::PianoRoll, { -100.0f, 100.0f });
            const auto resamplerId = seedResamplerWithSection (controller, wav.file);

            const auto audioInEdge = controller.connectEdge (upstream, 2, resamplerId, 1);
            const auto triggerEdge = controller.connectEdge (pianoRoll, 1, resamplerId, 3);
            const auto audioOutEdge = controller.connectEdge (resamplerId, 2, downstream, 1);
            expect (audioInEdge != invalidEdgeId && triggerEdge != invalidEdgeId && audioOutEdge != invalidEdgeId,
                   "all three fixture edges should connect");

            const auto newSampler = controller.convertResamplerToSampler (resamplerId, true, {}, sampleRate, blockSize);
            expect (newSampler != invalidNodeId, "Convert to Sampler (replace) should succeed");
            if (newSampler == invalidNodeId)
                return;

            expect (! controller.getGraphModel().containsNode (resamplerId), "replace mode must delete the original Resampler node");

            bool triggerRewired = false, audioOutRewired = false, audioInSurvived = false;
            for (const auto& [edgeId, edge] : controller.getGraphModel().getAllEdges())
            {
                if (edge.fromNode == pianoRoll && edge.toNode == newSampler && edge.toPort == 1)
                    triggerRewired = true;
                if (edge.fromNode == newSampler && edge.toNode == downstream)
                    audioOutRewired = true;
                if (edge.toNode == resamplerId || edge.fromNode == resamplerId)
                    audioInSurvived = true;
            }
            expect (triggerRewired, "Trigger In's edge should move to the new Sampler's MIDI In");
            expect (audioOutRewired, "Audio Out's edge should move to the new Sampler's Audio Out");
            expect (! audioInSurvived, "no edge should still reference the deleted Resampler node");
            expect (! controller.getGraphModel().containsEdge (audioInEdge),
                   "the Audio In edge must be dropped entirely - Sampler has no audio input");
        }

        // --- Copy mode ---
        {
            ProjectController controller;
            const auto upstream = controller.addNode (NodeKind::Gain, { -100.0f, 0.0f });
            const auto resamplerId = seedResamplerWithSection (controller, wav.file);
            const auto audioInEdge = controller.connectEdge (upstream, 2, resamplerId, 1);
            expect (audioInEdge != invalidEdgeId);

            const auto newSampler = controller.convertResamplerToSampler (resamplerId, false, { 30.0f, 0.0f }, sampleRate, blockSize);
            expect (newSampler != invalidNodeId, "Convert to Sampler (copy) should succeed");

            expect (controller.getGraphModel().containsNode (resamplerId), "copy mode must leave the original Resampler node in place");
            expect (controller.getGraphModel().containsEdge (audioInEdge), "copy mode must leave the Resampler's own edges untouched");
            expect (controller.getGraphModel().containsNode (newSampler), "the new Sampler should also exist");
        }
    }

    void runDuplicateGroupTest()
    {
        // Regression test: duplicating a Group node must deep-copy its
        // entire contents (every member, its own Group Input/Output
        // children included) rather than producing an empty shell.
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto b = controller.addNode (NodeKind::Gain, { 50.0f, 0.0f });
        controller.setParam (a, 1, 0.3f); // non-default Gain value, to prove the member's own params carry over
        const auto groupId = controller.createGroup ({ a, b }, "Group");
        expect (groupId != invalidNodeId);

        // Wire a -> b inside the group, so the internal-edge reconnect path
        // is exercised too (member duplication alone doesn't touch edges).
        const auto innerEdge = controller.connectEdge (a, 2, b, 1); // a Audio Out -> b Audio In
        expect (innerEdge != invalidEdgeId, "wiring the two members together should succeed");

        const auto groupCopy = controller.duplicateNode (groupId, { 200.0f, 0.0f }, 44100.0, 512);
        expect (groupCopy != invalidNodeId, "duplicating a Group should succeed");
        expect (groupCopy != groupId, "the duplicate Group must get its own id");

        std::vector<NodeId> copyMembers;
        NodeId copyInputId = invalidNodeId, copyOutputId = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != groupCopy)
                continue;
            if (desc.kind == NodeKind::GroupInput) copyInputId = id;
            else if (desc.kind == NodeKind::GroupOutput) copyOutputId = id;
            else copyMembers.push_back (id);
        }

        expect (copyInputId != invalidNodeId, "the duplicate Group should have its own new Group Input");
        expect (copyOutputId != invalidNodeId, "the duplicate Group should have its own new Group Output");
        expectEquals (static_cast<int> (copyMembers.size()), 2, "the duplicate Group should deep-copy both ordinary members");

        for (const auto memberId : copyMembers)
        {
            const auto* desc = controller.getGraphModel().getNodeDescriptor (memberId);
            expect (desc != nullptr && desc->kind == NodeKind::Gain);
        }

        // One of the two duplicated members should carry over a's non-default param.
        bool foundNonDefaultGain = false;
        for (const auto memberId : copyMembers)
            if (const auto* desc = controller.getGraphModel().getNodeDescriptor (memberId);
                desc != nullptr && std::abs (desc->params[0].defaultValue - 0.3f) < 1.0e-6f)
                foundNonDefaultGain = true;
        expect (foundNonDefaultGain, "the duplicated member corresponding to 'a' should carry over its own current param value");

        // The internal a->b edge should have been re-created between the two new members.
        bool foundInternalEdge = false;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
            if (std::find (copyMembers.begin(), copyMembers.end(), edge.fromNode) != copyMembers.end()
                && std::find (copyMembers.begin(), copyMembers.end(), edge.toNode) != copyMembers.end())
                foundInternalEdge = true;
        expect (foundInternalEdge, "the edge between the two original members should be re-created between their duplicates");

        // Original Group and its members must be untouched.
        expect (controller.getGraphModel().containsNode (groupId), "the original Group must still exist");
        expect (controller.getGraphModel().containsNode (a) && controller.getGraphModel().containsNode (b),
               "the original Group's members must still exist");

        expect (controller.canUndo(), "duplicating a Group should be undoable");
        controller.undo (44100.0, 512);
        expect (! controller.getGraphModel().containsNode (groupCopy), "a single undo() should remove the whole duplicated Group");
        for (const auto memberId : copyMembers)
            expect (! controller.getGraphModel().containsNode (memberId), "undo should also remove every duplicated member");
    }

    void runDuplicateNodesPreservesInternalEdgesTest()
    {
        // Regression test: duplicating several selected, linked nodes at
        // once must also duplicate the edge(s) between them, reconnecting
        // the fresh copies to each other the same way the originals were
        // wired - not just clone each node in isolation.
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto b = controller.addNode (NodeKind::Gain, { 100.0f, 0.0f });
        const auto outsider = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });

        const auto internalEdge = controller.connectEdge (a, 2, b, 1);           // a Audio Out -> b Audio In
        const auto externalEdge = controller.connectEdge (b, 2, outsider, 1);    // b Audio Out -> outsider Audio In
        expect (internalEdge != invalidEdgeId && externalEdge != invalidEdgeId);

        const auto newIds = controller.duplicateNodes ({ a, b }, { 10.0f, 10.0f }, 44100.0, 512);
        expectEquals (static_cast<int> (newIds.size()), 2, "both selected nodes should be duplicated");
        if (newIds.size() != 2)
            return;

        const auto newA = newIds[0];
        const auto newB = newIds[1];
        expect (newA != invalidNodeId && newB != invalidNodeId && newA != newB);

        bool foundNewInternalEdge = false;
        bool foundStrayExternalEdge = false;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
        {
            if (edge.fromNode == newA && edge.toNode == newB)
                foundNewInternalEdge = true;
            if (edge.fromNode == newB && edge.toNode == outsider)
                foundStrayExternalEdge = true; // would mean the duplicate got wired to the ORIGINAL outsider - wrong
        }

        expect (foundNewInternalEdge, "the edge between the two duplicated nodes should be re-created between their copies");
        expect (! foundStrayExternalEdge, "a duplicate must not be wired to a node outside the duplicated selection");

        // Originals and their own original wiring must be untouched.
        expect (controller.getGraphModel().containsEdge (internalEdge), "the original internal edge must survive");
        expect (controller.getGraphModel().containsEdge (externalEdge), "the original external edge must survive");

        expect (controller.canUndo(), "duplicateNodes should be undoable as one step");
        controller.undo (44100.0, 512);
        expect (! controller.getGraphModel().containsNode (newA) && ! controller.getGraphModel().containsNode (newB),
               "a single undo() should remove both duplicates (and their reconnected edge) together");
        expect (controller.getGraphModel().containsNode (a) && controller.getGraphModel().containsNode (b)
               && controller.getGraphModel().containsNode (outsider), "undo should not touch any original node");
    }

    void runDuplicateNodesSeedsModulationBaseValueTest()
    {
        // Regression: duplicating a modulated target TOGETHER WITH its
        // modulation source reconnects the Control edge between the two
        // copies, so a route is rebuilt for the copy - but nothing ever
        // seeds ModulationRouter's base-value cell for the copy's own
        // (nodeId, paramId). addLiveNode() restores the live processor's
        // param but not that cell; republishModulationRoutes()' Control-edge
        // branch trusts the cell to have been seeded once, at
        // setControlTarget time, which never runs for a duplicate. The
        // router then summed the modulation on top of 0 instead of the
        // source's real knob value, collapsing the copy's knob to the
        // bottom of its range.
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto macro = controller.addNode (NodeKind::Macro, { 150.0f, 0.0f });

        controller.setParam (gain, 1, 0.6f);                                     // distinctive non-zero base
        controller.setParam (macro, MacroProcessor::paramIdForKnob (1), 0.0f);   // source contributes nothing

        const auto port = controller.setControlTarget (gain, 1, true);
        expect (port.has_value(), "making Gain's param a modulation target should succeed");
        if (! port.has_value())
            return;

        const auto edge = controller.connectEdge (macro, MacroProcessor::portIdForKnob (1), gain, port->id);
        expect (edge != invalidEdgeId, "wiring Macro's Control Out into Gain's Control In should succeed");
        controller.setEdgeAmount (edge, 1.0f);

        // newIds is in request order (duplicateNodes iterates `ids` in order),
        // so newIds[0] is the Gain copy.
        const auto newIds = controller.duplicateNodes ({ gain, macro }, { 20.0f, 20.0f }, sampleRate, blockSize);
        expectEquals (static_cast<int> (newIds.size()), 2, "both selected nodes should duplicate");
        if (newIds.size() != 2)
            return;
        const auto newGain = newIds[0];

        auto& graph = controller.getAudioProcessorGraph();
        graph.setPlayConfigDetails (0, 2, sampleRate, blockSize);
        graph.prepareToPlay (sampleRate, blockSize);
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        graph.processBlock (buffer, midi);
        controller.getModulationRouter().deliverBlock();

        const auto originalLive = controller.getModulationRouter().tryGetLiveValue (gain, 1);
        expect (originalLive.has_value(), "the original modulated target should report a live value");
        if (originalLive.has_value())
            expectWithinAbsoluteError (*originalLive, 0.6f, 0.01f,
                                       "sanity: with the source contributing 0, the original resolves to its base");

        const auto copyLive = controller.getModulationRouter().tryGetLiveValue (newGain, 1);
        expect (copyLive.has_value(), "the duplicated modulated target should report a live value");
        if (copyLive.has_value())
            expectWithinAbsoluteError (*copyLive, 0.6f, 0.01f,
                                       "the copy's modulation route must sum against the source's base value (0.6), "
                                       "not a never-seeded 0 - the copy's knob otherwise collapses to the bottom of its range");

        graph.releaseResources();
    }

    void runCreateGroupTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto b = controller.addNode (NodeKind::Gain, { 100.0f, 50.0f });

        const auto groupId = controller.createGroup ({ a, b }, "My Group");
        expect (groupId != invalidNodeId, "createGroup should succeed with valid member ids");

        const auto* groupDesc = controller.getGraphModel().getNodeDescriptor (groupId);
        expect (groupDesc != nullptr && groupDesc->kind == NodeKind::Group, "the new node should be a Group");
        if (groupDesc == nullptr)
            return;
        expectEquals (groupDesc->name, juce::String ("My Group"), "the group's name should be as given");
        expectEquals (groupDesc->canvasPosition.x, 0.0f, "the group's position should be the members' bounding-box top-left");
        expectEquals (groupDesc->canvasPosition.y, 0.0f, "the group's position should be the members' bounding-box top-left");

        expectEquals (controller.getGraphModel().getNodeDescriptor (a)->parentGroupId, groupId,
                     "member a should be reparented to the new group");
        expectEquals (controller.getGraphModel().getNodeDescriptor (b)->parentGroupId, groupId,
                     "member b should be reparented to the new group");

        int inputCount = 0, outputCount = 0;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != groupId)
                continue;
            if (desc.kind == NodeKind::GroupInput) ++inputCount;
            if (desc.kind == NodeKind::GroupOutput) ++outputCount;
        }
        expectEquals (inputCount, 1, "createGroup should auto-create exactly one Group Input");
        expectEquals (outputCount, 1, "createGroup should auto-create exactly one Group Output");

        expect (controller.canUndo(), "createGroup should be undoable");
        controller.undo (44100.0, 512);

        expect (! controller.getGraphModel().containsNode (groupId), "a single undo() should remove the whole group");
        expectEquals (controller.getGraphModel().getNodeDescriptor (a)->parentGroupId,
                     static_cast<NodeId> (invalidNodeId),
                     "a single undo() must also un-reparent member a - it was the same user gesture, "
                     "not several separate ones");
    }

    void runCreateGroupAutoWiresBoundaryEdgesTest()
    {
        // Regression test: grouping nodes that already have external wiring
        // must not leave a direct edge naming an external node and a
        // now-internal member — such an edge stays live (audio keeps
        // flowing) but becomes permanently invisible on canvas, since no
        // single scope ever contains both endpoints at once. createGroup()
        // must instead auto-create a matching Group Input/Output port and
        // replace the one old edge with two new ones that DO each live
        // entirely within one scope.
        ProjectController controller;
        const auto src = controller.addNode (NodeKind::Gain, {});
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto dst = controller.addNode (NodeKind::Gain, {});

        const auto crossingIn = controller.connectEdge (src, 2, member, 1);     // src Audio Out -> member Audio In
        const auto crossingOut = controller.connectEdge (member, 2, dst, 1);    // member Audio Out -> dst Audio In
        expect (crossingIn != invalidEdgeId && crossingOut != invalidEdgeId, "both crossing edges should wire up before grouping");

        const auto groupId = controller.createGroup ({ member }, "Group");
        expect (groupId != invalidNodeId, "createGroup should succeed");

        expect (! controller.getGraphModel().containsEdge (crossingIn),
               "the old direct src->member edge must not survive grouping");
        expect (! controller.getGraphModel().containsEdge (crossingOut),
               "the old direct member->dst edge must not survive grouping");

        NodeId groupInputId = invalidNodeId, groupOutputId = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != groupId)
                continue;
            if (desc.kind == NodeKind::GroupInput) groupInputId = id;
            if (desc.kind == NodeKind::GroupOutput) groupOutputId = id;
        }
        expect (groupInputId != invalidNodeId && groupOutputId != invalidNodeId, "the group should have its usual Group Input/Output");
        if (groupInputId == invalidNodeId || groupOutputId == invalidNodeId)
            return;

        const auto* inputDesc = controller.getGraphModel().getNodeDescriptor (groupInputId);
        const auto* outputDesc = controller.getGraphModel().getNodeDescriptor (groupOutputId);
        expect (inputDesc != nullptr && inputDesc->ports.size() == 1, "Group Input should have gained exactly one auto-created port");
        expect (outputDesc != nullptr && outputDesc->ports.size() == 1, "Group Output should have gained exactly one auto-created port");
        if (inputDesc == nullptr || outputDesc == nullptr || inputDesc->ports.empty() || outputDesc->ports.empty())
            return;

        const auto* groupDesc = controller.getGraphModel().getNodeDescriptor (groupId);
        expect (groupDesc != nullptr && groupDesc->ports.size() == 2,
               "the Group's own mirrored port list should have both the auto-created input and output ports");

        const auto groupInPort = inputDesc->ports[0].id;
        const auto groupOutPort = outputDesc->ports[0].id;

        auto findEdge = [&] (NodeId from, PortId fromPort, NodeId to, PortId toPort)
        {
            for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
                if (edge.fromNode == from && edge.fromPort == fromPort && edge.toNode == to && edge.toPort == toPort)
                    return true;
            return false;
        };

        expect (findEdge (src, 2, groupId, groupInPort), "boundary cable: external src -> the Group's own mirrored input port");
        expect (findEdge (groupInputId, groupInPort, member, 1), "internal cable: Group Input -> member");
        expect (findEdge (member, 2, groupOutputId, groupOutPort), "internal cable: member -> Group Output");
        expect (findEdge (groupId, groupOutPort, dst, 1), "boundary cable: the Group's own mirrored output port -> external dst");
        expectEquals (controller.getGraphModel().getAllEdges().size(), (size_t) 5,
                     "each of the 2 original crossing edges should have become exactly 2 new ones, plus the default Mixer->Output edge");

        expect (controller.canUndo(), "the whole grouping gesture, including the boundary rewrite, should be one undo step");
        controller.undo (44100.0, 512);

        expect (! controller.getGraphModel().containsNode (groupId), "undo should remove the group entirely");
        expect (controller.getGraphModel().containsEdge (crossingIn) && controller.getGraphModel().containsEdge (crossingOut),
               "a single undo() must restore the ORIGINAL direct edges exactly (same ids), not leave dangling boundary edges behind");
        expectEquals (controller.getGraphModel().getAllEdges().size(), (size_t) 3,
                     "only the original 2 direct edges plus the default Mixer->Output edge should remain after undoing the whole gesture");
    }

    void runUngroupNestedTest()
    {
        ProjectController controller;
        const auto c = controller.addNode (NodeKind::Gain, {});

        const auto innerGroup = controller.createGroup ({ c }, "Inner");
        const auto outerGroup = controller.createGroup ({ innerGroup }, "Outer");

        NodeId innerInput = invalidNodeId, innerOutput = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != innerGroup)
                continue;
            if (desc.kind == NodeKind::GroupInput) innerInput = id;
            if (desc.kind == NodeKind::GroupOutput) innerOutput = id;
        }
        expect (innerInput != invalidNodeId && innerOutput != invalidNodeId,
               "the inner group should have its own Group Input/Output before ungrouping");

        expect (controller.ungroupNode (innerGroup), "ungrouping the inner group should succeed");

        expect (! controller.getGraphModel().containsNode (innerGroup), "the inner group's own shell should be gone");
        expect (! controller.getGraphModel().containsNode (innerInput) && ! controller.getGraphModel().containsNode (innerOutput),
               "the inner group's own Group Input/Output must be deleted, not promoted - they're meaningless "
               "outside their own group");
        expectEquals (controller.getGraphModel().getNodeDescriptor (c)->parentGroupId, outerGroup,
                     "node c must be promoted to the OUTER group, not all the way to root");
    }

    void runRemoveNodeOnGroupTest()
    {
        // Deleting a Group deletes what is inside it: every direct member,
        // the group's own Group Input/Output children, and, recursively, a
        // nested group's whole contents. Keeping the members instead is
        // ungroupNode's job (runUngroupNestedTest above). What must never
        // happen either way is a survivor left pointing at a deleted group
        // through a now-dangling parentGroupId - see ProjectController::
        // removeNode's own doc comment.
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto nested = controller.addNode (NodeKind::Gain, {});
        const auto innerGroup = controller.createGroup ({ nested }, "Inner");
        const auto groupId = controller.createGroup ({ a, innerGroup }, "Group");

        const auto nodeCountBefore = controller.getGraphModel().getAllNodes().size();

        controller.removeNode (groupId);

        expect (! controller.getGraphModel().containsNode (groupId), "the group itself should be gone");
        expect (! controller.getGraphModel().containsNode (a), "a direct member must be deleted with its group");
        expect (! controller.getGraphModel().containsNode (innerGroup),
               "a nested group must be deleted with its parent");
        expect (! controller.getGraphModel().containsNode (nested),
               "a nested group's own member must be deleted too, not promoted anywhere");

        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            juce::ignoreUnused (id);
            expect (desc.parentGroupId != groupId && desc.parentGroupId != innerGroup,
                   "no surviving node may still point at a deleted group");
        }

        controller.undo (44100.0, 512);
        expectEquals (controller.getGraphModel().getAllNodes().size(), nodeCountBefore,
                     "a single undo() should restore every deleted node, confirming it was one undo step");
        expect (controller.getGraphModel().containsNode (nested),
               "undo should bring the nested group's own member back too");
        expectEquals (controller.getGraphModel().getNodeDescriptor (nested)->parentGroupId, innerGroup,
                     "a restored member should be back inside the group it came from");
    }

    void runGroupPortEditingTest()
    {
        ProjectController controller;
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");

        NodeId groupInputId = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == groupId && desc.kind == NodeKind::GroupInput)
                groupInputId = id;
        expect (groupInputId != invalidNodeId, "the group should have an auto-created Group Input");
        if (groupInputId == invalidNodeId)
            return;

        const auto portId = controller.addGroupPort (groupInputId, PortKind::Audio, "Sidechain");
        expect (portId != 0, "addGroupPort should succeed on a Group Input node");

        const auto* ioDesc = controller.getGraphModel().getNodeDescriptor (groupInputId);
        expect (ioDesc != nullptr && ioDesc->ports.size() == 1, "the port should be added to the Group Input's own list");
        if (ioDesc == nullptr || ioDesc->ports.empty())
            return;
        expectEquals (ioDesc->ports[0].name, juce::String ("Sidechain"), "the port's name should match");
        expect (ioDesc->ports[0].direction == PortDirection::Out,
               "a Group Input's own port faces its members, so it's declared Out-direction");

        const auto* groupDesc = controller.getGraphModel().getNodeDescriptor (groupId);
        expect (groupDesc != nullptr && groupDesc->ports.size() == 1,
               "the port should be mirrored onto the parent Group's own list too");
        if (groupDesc == nullptr || groupDesc->ports.empty())
            return;
        expectEquals (groupDesc->ports[0].id, ioDesc->ports[0].id,
                     "the Group's mirrored port must share the same id as the Group Input's real one - "
                     "GraphModel::wireLiveConnection's redirect depends on this");
        expect (groupDesc->ports[0].direction == PortDirection::In,
               "the Group's mirrored copy faces outside, so its direction is the OPPOSITE of the child's own "
               "(In on the Group, since external nodes wire INTO this slot)");

        expect (controller.canUndo(), "addGroupPort should be undoable");

        // Wire something into the new port, on both the internal
        // (Group Input -> member) and external (outside -> Group) sides,
        // to prove removeGroupPort drops BOTH dangling edges, not just one.
        const auto internalEdge = controller.connectEdge (groupInputId, portId, member, 1);
        expect (internalEdge != invalidEdgeId, "wiring Group Input's new port to the member should succeed");
        const auto outsider = controller.addNode (NodeKind::Gain, {});
        const auto externalEdge = controller.connectEdge (outsider, 2, groupId, groupDesc->ports[0].id);
        expect (externalEdge != invalidEdgeId, "wiring an outside node into the Group's mirrored port should succeed");

        expect (controller.renameGroupPort (groupInputId, portId, "Sidechain In"), "renaming the port should succeed");
        expectEquals (controller.getGraphModel().getNodeDescriptor (groupInputId)->ports[0].name,
                     juce::String ("Sidechain In"), "the I/O node's own port should be renamed");
        expectEquals (controller.getGraphModel().getNodeDescriptor (groupId)->ports[0].name,
                     juce::String ("Sidechain In"), "the Group's mirrored port should be renamed too");

        expect (controller.removeGroupPort (groupInputId, portId), "removing the port should succeed");
        expect (controller.getGraphModel().getNodeDescriptor (groupInputId)->ports.empty(),
               "the port should be gone from the Group Input's own list");
        expect (controller.getGraphModel().getNodeDescriptor (groupId)->ports.empty(),
               "the port should be gone from the Group's mirrored list too");
        expect (! controller.getGraphModel().containsEdge (internalEdge),
               "removing the port must drop the internal edge that referenced it, not leave it dangling");
        expect (! controller.getGraphModel().containsEdge (externalEdge),
               "removing the port must ALSO drop the external edge that referenced the Group's mirrored copy");

        expect (! controller.removeGroupPort (groupInputId, portId), "removing an already-gone port should be rejected");
        expect (controller.addGroupPort (member, PortKind::Audio, "x") == 0,
               "addGroupPort should reject a node that isn't a Group Input/Output (returns 0, not a real port id)");
    }

    // A Control-kind boundary port (GroupIONode.tsx's "Control" option in
    // its Add Port picker) round-trips through the SAME addGroupPort/
    // removeGroupPort API PortKind::Audio already covers above - proving
    // the backend genuinely never needed a Control-specific code path (it
    // didn't reject Control before this feature either - only the
    // frontend picker and the live-delivery resolver were missing).
    // Topology/persistence only, matching this file's own convention -
    // real live-graph modulation delivery across the boundary is proven
    // separately by GraphModelTests.cpp's runGroupBoundaryModulationTest.
    void runGroupPortEditingControlKindTest()
    {
        ProjectController controller;
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");

        NodeId groupInputId = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == groupId && desc.kind == NodeKind::GroupInput)
                groupInputId = id;
        expect (groupInputId != invalidNodeId, "the group should have an auto-created Group Input");
        if (groupInputId == invalidNodeId)
            return;

        const auto portId = controller.addGroupPort (groupInputId, PortKind::Control, "Mod In");
        expect (portId != 0, "addGroupPort should accept PortKind::Control exactly like Audio/MIDI");

        const auto* ioDesc = controller.getGraphModel().getNodeDescriptor (groupInputId);
        expect (ioDesc != nullptr && ioDesc->ports.size() == 1 && ioDesc->ports[0].kind == PortKind::Control,
               "the Control port should land on the Group Input's own list with its kind intact");

        const auto* groupDesc = controller.getGraphModel().getNodeDescriptor (groupId);
        expect (groupDesc != nullptr && groupDesc->ports.size() == 1 && groupDesc->ports[0].kind == PortKind::Control,
               "the Control port should mirror onto the parent Group's own list, kind intact there too");

        // Wire a Macro through the whole boundary - external Macro ->
        // Group's Control-In -> GroupInput -> member's Control-In. Member
        // needs a real Control-In port of its own first.
        const auto memberControlPort = controller.setControlTarget (member, 1, true);
        expect (memberControlPort.has_value(), "the member's Gain param should accept a Control port");

        const auto macro = controller.addNode (NodeKind::Macro, {});   // Control Out at port id 1

        const auto crossingEdge = controller.connectEdge (macro, MacroProcessor::portIdForKnob (1), groupId, portId);
        expect (crossingEdge != invalidEdgeId, "the Macro should connect straight onto the Group's Control-In boundary port");
        const auto innerEdge = controller.connectEdge (groupInputId, portId, member, memberControlPort->id);
        expect (innerEdge != invalidEdgeId, "GroupInput's matching port should connect to the member's Control-In");

        // Persistence: an XML dump/reload must keep the boundary port's
        // kind, both copies (Group Input's own + the Group's mirror), and
        // the crossing/inner edges all intact - the same round-trip other
        // tests in this file already establish for other fields, applied
        // here to prove Control specifically survives (not just Audio/MIDI,
        // which the pre-existing runGroupPortEditingTest above already
        // covers).
        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);

        const auto* reloadedGroupInput = fromTree.getNodeDescriptor (groupInputId);
        expect (reloadedGroupInput != nullptr && reloadedGroupInput->ports.size() == 1
                    && reloadedGroupInput->ports[0].kind == PortKind::Control,
               "the Group Input's Control port should survive an XML round-trip with its kind intact");

        const auto* reloadedGroup = fromTree.getNodeDescriptor (groupId);
        expect (reloadedGroup != nullptr && reloadedGroup->ports.size() == 1
                    && reloadedGroup->ports[0].kind == PortKind::Control,
               "the Group's mirrored Control port should survive too");

        // Checked by id rather than a total edge count - a fresh
        // ProjectController already starts with its own default Mixer ->
        // Output edge (see the constructor's own default-project setup),
        // so the total count here is 3, not 2; what actually matters is
        // that both of THESE two specific Control edges survived.
        expect (fromTree.getEdge (crossingEdge) != nullptr,
               "the crossing (external -> Group) Control edge should survive the round-trip");
        expect (fromTree.getEdge (innerEdge) != nullptr,
               "the inner (GroupInput -> member) Control edge should survive the round-trip too");
    }

    void runMacroKnobGroupExposeTest()
    {
        ProjectController controller;
        const auto macro = controller.addNode (NodeKind::Macro, {});
        expect (controller.addMacroKnob (macro) && controller.addMacroKnob (macro), "should grow to three knobs");
        const auto groupId = controller.createGroup ({ macro }, "Group");

        const auto groupParams = [&] { return controller.getGraphModel().getNodeDescriptor (groupId)->params; };
        const auto mirrorOf = [&] (uint32_t sourceParam) -> std::optional<ParamDescriptor>
        {
            for (const auto& p : groupParams())
                if (p.groupExposedFromNode == macro && p.groupExposedFromParam == sourceParam)
                    return p;
            return std::nullopt;
        };

        expect (controller.setGroupParamExposed (macro, 1, true).has_value(), "knob 1 should expose");
        expect (controller.setGroupParamExposed (macro, 3, true).has_value(), "knob 3 should expose");

        expect (controller.renameMacroKnob (macro, 3, "Cutoff"), "rename should succeed");
        expect (mirrorOf (3).has_value() && mirrorOf (3)->name == "Cutoff", "the mirror should follow the rename");
        controller.undo (44100.0, 512);
        expect (mirrorOf (3).has_value() && mirrorOf (3)->name != "Cutoff", "undo should restore the mirror's name");
        controller.redo (44100.0, 512);
        expect (mirrorOf (3).has_value() && mirrorOf (3)->name == "Cutoff", "redo should rename the mirror again");

        // Removing knob 1 drops its mirror and shifts "Cutoff" from 3 to 2.
        expect (controller.removeMacroKnob (macro, 1), "removing knob 1 should succeed");
        expectEquals (groupParams().size(), (size_t) 1, "only the surviving knob's mirror should remain");
        expect (mirrorOf (2).has_value() && mirrorOf (2)->name == "Cutoff", "the mirror should follow its knob to id 2");
        const auto* macroDesc = controller.getGraphModel().getNodeDescriptor (macro);
        expect (macroDesc->params.size() == 2 && macroDesc->params[1].exposedToGroup && ! macroDesc->params[0].exposedToGroup,
               "only the renumbered Cutoff knob should still be flagged");

        // The mirror drives the knob it follows, not its old neighbour.
        controller.setParam (groupId, mirrorOf (2)->id, 0.7f);
        expectWithinAbsoluteError (controller.getGraphModel().getNodeDescriptor (macro)->params[1].defaultValue, 0.7f, 1.0e-6f,
                                   "writing the mirror should reach the renumbered knob");

        controller.undo (44100.0, 512);   // the setParam
        controller.undo (44100.0, 512);   // the removal, one step
        expectEquals (groupParams().size(), (size_t) 2, "undo should restore both mirrors");
        expect (mirrorOf (1).has_value() && mirrorOf (3).has_value(), "undo should restore the original sources");
        expect (controller.getGraphModel().getNodeDescriptor (macro)->params.size() == 3, "undo should restore the knob");
    }

    void runSetGroupParamExposedTest()
    {
        ProjectController controller;
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");

        expect (! controller.setGroupParamExposed (999, 1, true).has_value(), "an unknown node should be rejected");
        expect (! controller.setGroupParamExposed (member, 999, true).has_value(), "an unknown param should be rejected");

        const auto outsider = controller.addNode (NodeKind::Gain, {});   // lives at root, no parent Group
        expect (! controller.setGroupParamExposed (outsider, 1, true).has_value(),
               "a node with no parent Group should be rejected");

        const auto mirror = controller.setGroupParamExposed (member, 1, true);
        expect (mirror.has_value(), "exposing a valid member param should succeed");
        expect (controller.canUndo(), "exposing a param should be undoable");
        expect (controller.getGraphModel().getNodeDescriptor (member)->params[0].exposedToGroup,
               "the source param should be flagged exposedToGroup");
        expectEquals (controller.getGraphModel().getNodeDescriptor (groupId)->params.size(), (size_t) 1,
                      "the Group should now carry exactly one mirrored param");

        // Undo/redo resync GraphModel from the tree (ProjectState::loadInto)
        // - the same code path a save/reload uses - so this doubles as a
        // persistence round-trip check for both copies at once.
        controller.undo (44100.0, 512);
        expect (controller.getGraphModel().getNodeDescriptor (groupId)->params.empty(),
               "undo should remove the mirror, in the same one step");
        expect (! controller.getGraphModel().getNodeDescriptor (member)->params[0].exposedToGroup,
               "undo should clear the source's exposedToGroup flag too, in the same one step");

        controller.redo (44100.0, 512);
        expectEquals (controller.getGraphModel().getNodeDescriptor (groupId)->params.size(), (size_t) 1,
                      "redo should restore the mirror");
        expect (controller.getGraphModel().getNodeDescriptor (member)->params[0].exposedToGroup,
               "redo should restore the exposedToGroup flag");

        // A value written through the MIRROR (the Group's own box) should
        // reach the real source and survive undo/redo's tree resync with
        // both copies still agreeing - proves ProjectController::setParam's
        // "persist the other side too" mirroring actually lands in the tree,
        // not just GraphModel's in-memory state.
        const auto mirrorParamId = controller.getGraphModel().getNodeDescriptor (groupId)->params[0].id;
        controller.setParam (groupId, mirrorParamId, 0.3f);
        controller.undo (44100.0, 512);   // undoes the setParam commit only
        controller.redo (44100.0, 512);
        expectWithinAbsoluteError (controller.getGraphModel().getNodeDescriptor (member)->params[0].defaultValue,
                                   0.3f, 1.0e-6f,
                                   "the source's value should survive an undo/redo resync in sync with the mirror");
        expectWithinAbsoluteError (controller.getGraphModel().getNodeDescriptor (groupId)->params[0].defaultValue,
                                   0.3f, 1.0e-6f,
                                   "the mirror's own value should survive the same resync");

        // Cleanup: removing the exposed member drops the mirror, as part of
        // the member's own one-undo-step removal.
        controller.removeNode (member);
        expect (controller.getGraphModel().getNodeDescriptor (groupId)->params.empty(),
               "deleting the exposed member should drop its mirror from the Group");
        controller.undo (44100.0, 512);
        expectEquals (controller.getGraphModel().getNodeDescriptor (groupId)->params.size(), (size_t) 1,
                      "undoing the member's removal should restore the mirror too, in the same one step");

        // Cleanup: ungrouping clears the promoted member's now-dangling
        // exposedToGroup flag, still as one undo step for the whole
        // operation - the invariant ungroupNode guarantees (removeNode on
        // the same Group would delete the member outright instead, see
        // runRemoveNodeOnGroupTest above).
        expect (controller.ungroupNode (groupId), "ungrouping should succeed");
        const auto* promoted = controller.getGraphModel().getNodeDescriptor (member);
        expect (promoted != nullptr, "the member should survive ungrouping, promoted to root");
        expect (! promoted->params[0].exposedToGroup,
               "the promoted member's exposedToGroup flag should be cleared - nothing left to point at");

        controller.undo (44100.0, 512);
        expect (controller.getGraphModel().getNodeDescriptor (member)->params[0].exposedToGroup,
               "undoing the ungroup should restore the exposedToGroup flag too, in the same one step");
    }

    // A Group's exposed-param mirror (the "grp" button) can itself become
    // a modulation target via the SAME setControlTarget API any other
    // param uses - proving the mirror's own Control-In port (minted on the
    // GROUP, independent of whether the real source has its own separate
    // one) persists correctly, is undoable, and is cleaned up if the
    // param is un-exposed while still mapped. Real delivery through the
    // mirror is proven separately by GraphModelTests.cpp's
    // runGroupExposedParamModulationTest.
    void runControlTargetOnGroupMirrorTest()
    {
        ProjectController controller;
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto groupId = controller.createGroup ({ member }, "Group");

        const auto mirror = controller.setGroupParamExposed (member, 1, true);
        expect (mirror.has_value(), "exposing the member's Gain param should succeed");

        const auto mirrorPort = controller.setControlTarget (groupId, mirror->id, true);
        expect (mirrorPort.has_value(), "the mirror's own param should accept a Control port, same as any other node's");
        expect (controller.getGraphModel().getNodeDescriptor (groupId)->params[0].mappedControlPort == mirrorPort->id,
               "the Group's mirror param should carry the new port id");
        expect (controller.getGraphModel().getNodeDescriptor (member)->params[0].mappedControlPort == std::nullopt,
               "the real source's own param must stay un-mapped - the mirror's port is a separate surface");
        expect (controller.canUndo(), "mapping the mirror as a Control target should be undoable");

        const auto lfo = controller.addNode (NodeKind::Lfo, {});
        const auto edge = controller.connectEdge (lfo, 1, groupId, mirrorPort->id);
        expect (edge != invalidEdgeId, "an LFO's Control Out should connect onto the Group's mirrored Control-In port");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloadedGroup = fromTree.getNodeDescriptor (groupId);
        expect (reloadedGroup != nullptr && ! reloadedGroup->params.empty()
                    && reloadedGroup->params[0].mappedControlPort == mirrorPort->id,
               "the mirror's own Control-In mapping should survive an XML round-trip");
        expect (fromTree.getEdge (edge) != nullptr, "the LFO -> mirror edge should survive the round-trip too");

        // Un-exposing while the mirror is still its own modulation target
        // must clean up BOTH the mirror param entry AND its own dangling
        // Control-In port/edge - not just the param, which would otherwise
        // leave the Group with an orphaned port and a still-wired edge
        // pointing at nothing.
        const auto removed = controller.setGroupParamExposed (member, 1, false);
        expect (removed.has_value(), "un-exposing should succeed even with the mirror itself mapped");
        expect (controller.getGraphModel().getNodeDescriptor (groupId)->ports.empty(),
               "un-exposing should remove the mirror's own Control-In port from the Group");
        expect (! controller.getGraphModel().containsEdge (edge),
               "un-exposing should drop the edge that was wired into the mirror's own port");
    }

    void runNewProjectTest()
    {
        ProjectController controller;

        // Build up a bunch of state newProject() must discard: extra nodes,
        // a non-default tempo, a dirty flag, a currentProjectFile, and some
        // undo history.
        const auto gain = controller.addNode (NodeKind::Gain, { 10.0f, 20.0f });
        const auto pan = controller.addNode (NodeKind::Pan, { 30.0f, 40.0f });
        controller.connectEdge (gain, 2, pan, 1);
        controller.setTempo (140.0);
        expect (controller.canUndo(), "sanity check - the setup above should have left undo history");
        expect (controller.isDirty(), "sanity check - the setup above should have left the project dirty");

        controller.newProject (135.0);

        // canUndo() reads true here, same as right after a brand-new
        // ProjectController() itself constructs - the default Output/Mixer
        // creation below newProject()'s own resetToEmpty() call opens fresh
        // undo transactions of its own. What resetToEmpty()'s
        // clearUndoHistory() call actually guarantees is that there is
        // nothing BEFORE those transactions to undo back into - the
        // discarded project's own history is gone, not "undo is now
        // unavailable".
        expect (! controller.isDirty(), "a fresh project should not read as dirty, same as a brand-new ProjectController");
        expect (! controller.canRedo(), "newProject should wipe redo history too");
        expect (controller.getCurrentProjectFile() == juce::File{},
               "newProject should reset currentProjectFile - there is no file behind the new blank project");
        expectWithinAbsoluteError (controller.getGraphModel().getTransportState().getTempo(), 135.0, 1.0e-9,
                                   "newProject should apply the tempo it was given, not carry over the discarded project's");

        expect (controller.getGraphModel().getNodeDescriptor (gain) == nullptr,
               "the old Gain node should be gone");
        expect (controller.getGraphModel().getNodeDescriptor (pan) == nullptr,
               "the old Pan node should be gone");

        // Same default starting point a fresh ProjectController() itself
        // builds - see its own constructor comment - Output (id 1) + Mixer
        // (id 2) pre-wired together, and nextNodeId restarted from there.
        const auto* outputDesc = controller.getGraphModel().getNodeDescriptor (1);
        expect (outputDesc != nullptr && outputDesc->kind == NodeKind::Output,
               "node id 1 should be a fresh default Output node");
        const auto* mixerDesc = controller.getGraphModel().getNodeDescriptor (2);
        expect (mixerDesc != nullptr && mixerDesc->kind == NodeKind::Mixer,
               "node id 2 should be a fresh default Mixer node");
        expectEquals (controller.getGraphModel().getAllNodes().size(), (size_t) 2,
                      "the new project should contain exactly the default Output+Mixer, nothing carried over");
        expectEquals (controller.getGraphModel().getAllEdges().size(), (size_t) 1,
                      "the default Mixer->Output edge should be wired, same as a fresh ProjectController");

        const auto nextId = controller.addNode (NodeKind::Gain, {});
        expectEquals (nextId, (NodeId) 3, "node ids should restart cleanly at 3 after the two default nodes, not collide with the discarded project's own ids");

        // The real "undo history was wiped" guarantee: resetToEmpty()'s
        // clearUndoHistory() means canUndo() stays true after newProject()
        // (the fresh default Output+Mixer/edge open their own transactions,
        // same as right after a brand-new ProjectController() constructs -
        // those alone are always undoable, all the way down to nothing),
        // but the discarded gain/pan project must never become reachable
        // again no matter how far back undo goes.
        controller.undo (44100.0, 512);   // undoes the addNode(Gain) just above
        while (controller.canUndo())
        {
            controller.undo (44100.0, 512);
            expect (controller.getGraphModel().getNodeDescriptor (gain) == nullptr && controller.getGraphModel().getNodeDescriptor (pan) == nullptr,
                   "the discarded project's own nodes should never reappear via undo - newProject() wiped that history");
        }
        expectEquals (controller.getGraphModel().getAllNodes().size(), (size_t) 0,
                      "undoing every remaining step should bottom out at nothing, not the discarded project's nodes");
    }

    // The empirical proof AudioLoopProcessor.h's own "dynamic buses" DESIGN
    // NOTE calls for: real AudioProcessor::addBus() on a live node inside a
    // real AudioProcessorGraph (ProjectController's own), not just the
    // source-level analysis. Mirrors addMixerInput's own test shape (grow,
    // check the new port, check persistence, check undo is its own step).
    void runAudioLoopAddTrackTest()
    {
        ProjectController controller;
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});

        const auto* initialDesc = controller.getGraphModel().getNodeDescriptor (audioLoop);
        expect (initialDesc != nullptr);
        expectEquals (initialDesc->audioLoopTracks.size(), (size_t) 1, "a freshly-added AudioLoop node starts with exactly one track");

        auto* liveInitial = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (audioLoop));
        expect (liveInitial != nullptr);
        expectEquals (liveInitial->getBusCount (false), 2, "master + 1 starting track bus, live");

        expect (controller.addAudioLoopTrack (audioLoop), "adding a second track should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (audioLoop);
        expectEquals (desc->audioLoopTracks.size(), (size_t) 2, "should now have 2 tracks");

        const auto& newPort = desc->ports.back();
        expect (newPort.kind == PortKind::Audio && newPort.direction == PortDirection::Out,
               "the grown port should itself be an Audio Out");
        expectEquals ((int) newPort.id, 101, "track 2's port id should be 100 + 1");
        expect (newPort.name == "Track 2 Out", "the new track's display name should be sequential");

        auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (audioLoop));
        expect (live != nullptr);
        expectEquals (live->getBusCount (false), 3, "master + 2 track buses, live - a real addBus(), not just a descriptor edit");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        expectEquals (fromTree.getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 2,
                      "the grown track must be persisted in the tree too");

        // Adding a track is its own standalone user gesture, so it's its
        // own undo step.
        controller.undo (44100.0, 512);
        expectEquals (controller.getGraphModel().getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 1,
                      "one undo should remove exactly the grown track");
    }

    // The interesting case, mirroring runMixerRemoveInputTest's own shape:
    // AudioProcessor::removeBus() only ever drops the TRAILING bus (see
    // AudioLoopProcessor.h's own DESIGN NOTE), so removing a middle track
    // must renumber every survivor after it - both the descriptor's ports
    // AND the live bus index a surviving edge resolves against - while the
    // actual live bus count still only ever shrinks by exactly one, off the
    // end, regardless of which logical track was removed.
    void runAudioLoopRemoveTrackTest()
    {
        ProjectController controller;
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 2 tracks");
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 3 tracks");

        const auto gainA = controller.addNode (NodeKind::Gain, {});
        const auto gainC = controller.addNode (NodeKind::Gain, {});

        // Wire track 1 (port 100) and track 3 (port 102) out to two Gain
        // nodes' inputs - track 2 (port 101, about to be removed) stays
        // unwired.
        const auto edgeTrack1 = controller.connectEdge (audioLoop, 100, gainA, 1);
        const auto edgeTrack3 = controller.connectEdge (audioLoop, 102, gainC, 1);
        expect (edgeTrack1 != invalidEdgeId && edgeTrack3 != invalidEdgeId, "wiring both surviving tracks' outputs should succeed");

        expect (controller.removeAudioLoopTrack (audioLoop, 101), "removing track 2 (port 101) should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (audioLoop);
        expectEquals (desc->audioLoopTracks.size(), (size_t) 2, "should be down to 2 tracks");

        // Old track 3 (port 102) must have renumbered DOWN to track 2 (port 101).
        const auto survivorPort = std::find_if (desc->ports.begin(), desc->ports.end(),
                                                [] (const PortDescriptor& p) { return p.id == 101; });
        expect (survivorPort != desc->ports.end() && survivorPort->name == "Track 2 Out",
               "the survivor's port id/name must renumber to 101/\"Track 2 Out\"");
        expect (std::find_if (desc->ports.begin(), desc->ports.end(),
                              [] (const PortDescriptor& p) { return p.id == 102; }) == desc->ports.end(),
               "the old port id 102 must no longer exist");

        expect (controller.getGraphModel().containsEdge (edgeTrack3), "the survivor's edge must still exist");
        const auto* survivorEdge = controller.getGraphModel().getEdge (edgeTrack3);
        expect (survivorEdge != nullptr && survivorEdge->fromPort == 101,
               "the survivor's edge must be re-pointed at the new port id 101, not left at the old id 102");
        expect (controller.getGraphModel().containsEdge (edgeTrack1), "track 1's own unrelated edge must be untouched");

        auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (audioLoop));
        expect (live != nullptr);
        expectEquals (live->getBusCount (false), 3, "master + 2 surviving track buses, live - removeBus() drops exactly one trailing bus");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloaded = fromTree.getNodeDescriptor (audioLoop);
        expectEquals (reloaded->audioLoopTracks.size(), (size_t) 2, "the removal must be persisted in the tree too");
        expect (fromTree.containsEdge (edgeTrack3), "the re-pointed edge must be persisted in the tree too");
        const auto* reloadedEdge = fromTree.getEdge (edgeTrack3);
        expect (reloadedEdge != nullptr && reloadedEdge->fromPort == 101,
               "the re-pointed edge's new fromPort must be persisted, not the stale old one");

        // Down to the floor: an AudioLoop always keeps at least one track.
        expect (controller.removeAudioLoopTrack (audioLoop, 101), "removing the second remaining track should succeed, leaving exactly one");
        expectEquals (controller.getGraphModel().getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 1);

        expect (! controller.removeAudioLoopTrack (audioLoop, 100), "removing the last remaining track must be refused");
        expectEquals (controller.getGraphModel().getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 1,
                      "a refused removal must not have changed anything");

        expect (! controller.removeAudioLoopTrack (audioLoop, 999), "an unknown port id must be refused");
        expect (! controller.removeAudioLoopTrack (gainA, 1), "a non-AudioLoop node must be refused");
    }

    // Proves the full ProjectController::setAudioLoopTracks pipeline end to
    // end: samplePath -> resolveAudioLoopSample (real file on disk, via the
    // same sampleFormatManager pipeline loadSample() uses) -> a resolved
    // ClipSnapshot the live AudioLoopProcessor actually renders - not just
    // that the descriptor/tree round-trip correctly (already covered
    // elsewhere), but that the cache genuinely wires real audio through.
    void runAudioLoopSetTracksAndCacheTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.6f, sampleRate, 4000);

        ProjectController controller;
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});

        AudioLoopTrackDescriptor track;
        track.clips.push_back ({ wav.file.getFullPathName(), 0.0, 4.0, 0.0 });
        // A second clip on the same track, referencing the SAME file -
        // exercises the cache's dedup path (both resolve to one decoded
        // buffer, not two independent decodes).
        track.clips.push_back ({ wav.file.getFullPathName(), 4.0, 4.0, 0.0 });

        expect (controller.setAudioLoopTracks (audioLoop, { track }, 8.0), "setting clips should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (audioLoop);
        expectEquals (desc->audioLoopTracks.size(), (size_t) 1);
        expectEquals (desc->audioLoopTracks[0].clips.size(), (size_t) 2, "both clips should be recorded on the descriptor");
        expectWithinAbsoluteError (desc->audioLoopLengthBeats, 8.0, 1.0e-9, "loop length should be recorded on the descriptor");

        auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (audioLoop));
        expect (live != nullptr);

        // Direct processBlock() call, same "no graph needed to test a
        // node's own logic" precedent AudioLoopProcessorTests.cpp already
        // establishes - a fresh isolated TransportState rather than this
        // ProjectController's own (getTransportState()), since what's under
        // test here is the ProjectController-level cache/resolution wiring,
        // not the playback state machine itself (already covered
        // exhaustively in AudioLoopProcessorTests.cpp) or transport sharing.
        TransportState transport;
        transport.setSampleRate (sampleRate);
        live->setPlayHead (&transport);
        live->prepareToPlay (sampleRate, blockSize);
        controller.setParam (audioLoop, AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        controller.setParam (audioLoop, AudioLoopProcessor::loopModeParamId, 0.0f);      // Loop

        juce::AudioBuffer<float> buffer (live->getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        live->processBlock (buffer, midi);

        expect (buffer.getMagnitude (0, blockSize) > 0.0f, "a resolved clip from a real file on disk should actually render audio");

        // A missing file must leave that clip silent, not crash or throw.
        AudioLoopTrackDescriptor missingTrack;
        missingTrack.clips.push_back ({ "C:\\nonexistent\\path\\to\\nothing.wav", 0.0, 4.0, 0.0 });
        expect (controller.setAudioLoopTracks (audioLoop, { missingTrack }, 8.0),
               "setting clips should still succeed even with an unreadable path");

        buffer.clear();
        live->processBlock (buffer, midi);
        expectEquals (buffer.getMagnitude (0, blockSize), 0.0f, "a clip whose file no longer resolves should render silence, not crash");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloaded = fromTree.getNodeDescriptor (audioLoop);
        expectEquals (reloaded->audioLoopTracks[0].clips.size(), (size_t) 1, "the clip list must be persisted in the tree too");
        expect (reloaded->audioLoopTracks[0].clips[0].samplePath == "C:\\nonexistent\\path\\to\\nothing.wav",
               "the clip's sample path must round-trip even though the file itself doesn't resolve");
    }

    // AudioLoop editor Tier 1 §2.4: proves ProjectController::
    // resolveAudioLoopTracks' own solo resolution end to end through a real
    // live render (resolveAudioLoopTracks itself is private - this observes
    // its effect the same way runAudioLoopSetTracksAndCacheTest observes the
    // sample cache, by driving the live processor directly). Three tracks,
    // same file/level on each so any silence can only be explained by
    // audibility, not by content.
    void runAudioLoopSoloResolutionTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        TempWavFile wav;
        writeConstantWavFile (wav.file, 0.5f, sampleRate, 4000);

        ProjectController controller;
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 2 tracks");
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 3 tracks");

        AudioLoopTrackDescriptor track0, track1, track2;
        track0.clips.push_back ({ wav.file.getFullPathName(), 0.0, 4.0, 0.0 });
        track1.clips.push_back ({ wav.file.getFullPathName(), 0.0, 4.0, 0.0 });
        track2.clips.push_back ({ wav.file.getFullPathName(), 0.0, 4.0, 0.0 });
        track1.soloed = true;   // only track 1 (the middle one) is soloed

        expect (controller.setAudioLoopTracks (audioLoop, { track0, track1, track2 }, 8.0), "setting tracks should succeed");

        auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (audioLoop));
        expect (live != nullptr);
        if (live == nullptr)
            return;

        TransportState transport;
        transport.setSampleRate (sampleRate);
        live->setPlayHead (&transport);
        live->prepareToPlay (sampleRate, blockSize);
        controller.setParam (audioLoop, AudioLoopProcessor::triggerModeParamId, 0.0f);   // Global
        controller.setParam (audioLoop, AudioLoopProcessor::loopModeParamId, 0.0f);      // Loop

        juce::AudioBuffer<float> buffer (live->getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        buffer.clear();
        live->processBlock (buffer, midi);

        auto master = live->getBusBuffer (buffer, false, 0);
        auto bus0 = live->getBusBuffer (buffer, false, 1);
        auto bus1 = live->getBusBuffer (buffer, false, 2);
        auto bus2 = live->getBusBuffer (buffer, false, 3);

        expectEquals (bus0.getMagnitude (0, blockSize), 0.0f, "an unsoloed track must resolve silent while another track is soloed");
        expect (bus1.getMagnitude (0, blockSize) > 0.0f, "the soloed track must stay audible");
        expectEquals (bus2.getMagnitude (0, blockSize), 0.0f, "an unsoloed track must resolve silent while another track is soloed");
        expect (master.getMagnitude (0, blockSize) > 0.0f, "the master mix should carry the soloed track's own contribution");

        // Mute beats solo on the same track.
        track1.muted = true;   // still soloed, now also muted
        expect (controller.setAudioLoopTracks (audioLoop, { track0, track1, track2 }, 8.0), "re-setting tracks should succeed");

        buffer.clear();
        live->processBlock (buffer, midi);
        auto masterMuted = live->getBusBuffer (buffer, false, 0);
        auto bus1Muted = live->getBusBuffer (buffer, false, 2);

        expectEquals (bus1Muted.getMagnitude (0, blockSize), 0.0f,
                     "a track that is both muted and soloed must resolve silent - mute beats solo");
        expectEquals (masterMuted.getMagnitude (0, blockSize), 0.0f,
                     "with the only soloed track also muted, nothing should reach the master mix");
    }

    void runPianoRollModLaneTest()
    {
        ProjectController controller;
        const auto roll = controller.addNode (NodeKind::PianoRoll, { 0.0f, 0.0f });
        const auto gain = controller.addNode (NodeKind::Gain, { 300.0f, 0.0f });
        const auto modPort = portIdForPianoRollLane (1);

        const auto hasModPort = [&]
        {
            const auto* d = controller.getGraphModel().getNodeDescriptor (roll);
            return d != nullptr && std::any_of (d->ports.begin(), d->ports.end(), [&] (const PortDescriptor& p) { return p.id == modPort; });
        };

        PianoRollLane lane;
        lane.id = 1;
        lane.kind = PianoRollLaneKind::Mod;
        lane.points = { { 0.0, 0.5f, 0.0f } };
        expect (controller.setPianoRollLanes (roll, { lane }));
        expect (hasModPort(), "a mod lane adds its Control Out");

        // Wire it to the Gain's level, then drop the lane.
        const auto* gainDesc = controller.getGraphModel().getNodeDescriptor (gain);
        expect (gainDesc != nullptr && ! gainDesc->params.empty());
        if (gainDesc == nullptr || gainDesc->params.empty())
            return;
        const auto target = controller.setControlTarget (gain, gainDesc->params[0].id, true);
        expect (target.has_value(), "the Gain param takes a Control In");
        if (! target.has_value())
            return;
        const auto edge = controller.connectEdge (roll, modPort, gain, target->id);
        expect (edge != invalidEdgeId, "the mod lane wires to the param");

        expect (controller.setPianoRollLanes (roll, {}));
        expect (! hasModPort(), "removing the lane removes its port");
        expect (! controller.getGraphModel().containsEdge (edge), "and its edge");

        controller.undo (44100.0, 512);
        expect (hasModPort(), "one undo brings the port back");
        expect (controller.getGraphModel().containsEdge (edge), "and the edge");
        const auto* d = controller.getGraphModel().getNodeDescriptor (roll);
        expect (d != nullptr && d->pianoRollLanes.size() == 1, "and the lane");
    }
    void runMidiRecorderRestoreAndPersistenceTest()
    {
        constexpr double sampleRate = 44100.0;
        constexpr int blockSize = 512;

        ProjectController controller;
        const auto id = controller.addNode (NodeKind::MidiRecorder, { 0.0f, 0.0f });

        auto* live = dynamic_cast<MidiRecorderProcessor*> (controller.getGraphModel().getLiveProcessor (id));
        expect (live != nullptr, "MidiRecorder should have a live processor");
        if (live == nullptr)
            return;

        TransportState transport;
        transport.setSampleRate (sampleRate);
        transport.setTempo (120.0);
        live->setPlayHead (&transport);
        live->prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (0, blockSize);

        auto recordOneNote = [&] (int pitch)
        {
            controller.setParam (id, MidiRecorderProcessor::armParamId, 1.0f);   // arms + armAndPrepare() via setParam's own branch
            transport.play();

            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, pitch, 1.0f), 0);
            live->processBlock (buffer, midi);
            transport.advance (blockSize);

            midi.clear();
            midi.addEvent (juce::MidiMessage::noteOff (1, pitch), 0);
            live->processBlock (buffer, midi);
            transport.advance (blockSize);

            transport.stop();
            midi.clear();
            live->processBlock (buffer, midi);   // lets the falling edge fire before finalize - see class DESIGN NOTE

            controller.setParam (id, MidiRecorderProcessor::armParamId, 0.0f);   // disarms + finalizeMidiRecorderTakes() auto-commits
        };

        recordOneNote (60);
        const auto* descAfterTake1 = controller.getGraphModel().getNodeDescriptor (id);
        expect (descAfterTake1 != nullptr && descAfterTake1->midiNotes.size() == 1,
               "take 1 should auto-commit as the live pattern");
        if (descAfterTake1 != nullptr && descAfterTake1->midiNotes.size() == 1)
            expectEquals (descAfterTake1->midiNotes[0].pitch, 60);

        recordOneNote (67);
        const auto* descAfterTake2 = controller.getGraphModel().getNodeDescriptor (id);
        expect (descAfterTake2 != nullptr && descAfterTake2->midiNotes.size() == 1 && descAfterTake2->midiNotes[0].pitch == 67,
               "take 2 should now be the live pattern - auto-commit replaces, not merges");

        const auto history = controller.getMidiRecorderTakeHistory (id);
        expectEquals ((int) history.size(), 2, "both takes should appear in history");

        const auto rollId = controller.createPianoRollFromMidiRecorderTake (id, 0);
        expect (rollId != invalidNodeId, "exporting take 0 to a PianoRoll should succeed");
        const auto* roll = controller.getGraphModel().getNodeDescriptor (rollId);
        expect (roll != nullptr && roll->kind == NodeKind::PianoRoll, "the new node should be a PianoRoll");
        expect (roll != nullptr && roll->midiNotes.size() == 1 && roll->midiNotes[0].pitch == 60,
               "the new PianoRoll should hold take 0's own pitch-60 note, not take 1's pitch-67 note");
        const auto* recorderAfterExport = controller.getGraphModel().getNodeDescriptor (id);
        expect (recorderAfterExport != nullptr && recorderAfterExport->midiNotes.size() == 1
                    && recorderAfterExport->midiNotes[0].pitch == 67,
               "exporting must not touch the recorder's own pattern");

        expect (controller.createPianoRollFromMidiRecorderTake (id, 99) == invalidNodeId,
               "an out-of-range takeIndex should be rejected");

        // Persistence: both patterns round-trip through the project XML;
        // take history has no gate anywhere in ProjectState (nothing ever
        // writes it there), so a fresh reload has nothing to read it back
        // from - confirming it's genuinely session-only, not silently
        // persisted.
        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump should parse back as a valid tree");
        state.loadInto (fromTree);
        const auto* reloaded = fromTree.getNodeDescriptor (id);
        expect (reloaded != nullptr, "MidiRecorder node should survive an XML round-trip");
        if (reloaded != nullptr)
        {
            expectEquals (reloaded->midiNotes.size(), (size_t) 1, "the recorder's pattern should round-trip");
            if (reloaded->midiNotes.size() == 1)
                expectEquals (reloaded->midiNotes[0].pitch, 67);
        }
        const auto* reloadedRoll = fromTree.getNodeDescriptor (rollId);
        expect (reloadedRoll != nullptr && reloadedRoll->midiNotes.size() == 1 && reloadedRoll->midiNotes[0].pitch == 60,
               "the exported PianoRoll should round-trip");
    }

    // setSequencerRate is the one composite Sequencer operation that must
    // rescale the WHOLE stored pattern in lockstep with the Rate param
    // change (see this method's own comment in ProjectController.cpp) - a
    // regression test living here rather than SequencerProcessorTests.cpp
    // because the rescale itself is ProjectController's own job, not the
    // live processor's (which only ever reads whatever rate is currently
    // live - see SequencerProcessor.h's own top-of-file comment).
    void runSetSequencerRateTest()
    {
        ProjectController controller;
        const auto seq = controller.addNode (NodeKind::Sequencer, { 0.0f, 0.0f });

        // Two steps at the default rate (index 1, 0.25 beats/step): step 0
        // at beat 0, step 1 at beat 0.25, each with a 50% Decay fraction
        // (0.125 beats). Pattern length 1.0 beat (4 steps).
        controller.setSequencerSteps (seq, { { 60, 0.0, 0.125, 1.0f }, { 60, 0.25, 0.125, 0.8f } }, 1.0);

        controller.setSequencerRate (seq, 3);   // beatsPerDivision[3] = 1.0 beat/step, ratio 1.0/0.25 = 4

        const auto* afterRate = controller.getGraphModel().getNodeDescriptor (seq);
        expect (afterRate != nullptr, "Sequencer node should still exist");
        if (afterRate == nullptr)
            return;

        const auto rateParamIt = std::find_if (afterRate->params.begin(), afterRate->params.end(),
                                                [] (const ParamDescriptor& p) { return p.id == SequencerProcessor::rateParamId; });
        expect (rateParamIt != afterRate->params.end(), "the Rate param should exist");
        if (rateParamIt != afterRate->params.end())
            expectEquals ((int) std::round (rateParamIt->defaultValue), 3, "the Rate param should now read index 3");

        expectEquals ((int) afterRate->midiNotes.size(), 2, "both steps should survive the rescale");
        expectWithinAbsoluteError (afterRate->patternLengthBeats, 4.0, 1.0e-9,
                                   "pattern length should scale by the same 4x ratio (1.0 -> 4.0 beats)");
        if (afterRate->midiNotes.size() == 2)
        {
            expectWithinAbsoluteError (afterRate->midiNotes[0].startBeat, 0.0, 1.0e-9);
            expectWithinAbsoluteError (afterRate->midiNotes[0].lengthBeats, 0.5, 1.0e-9,
                                       "0.125 beats scaled 4x = 0.5 beats - same 50% Decay fraction of the new, "
                                       "longer step");
            expectWithinAbsoluteError (afterRate->midiNotes[1].startBeat, 1.0, 1.0e-9,
                                       "step 1 (was beat 0.25) should now sit at beat 1.0 - the same step INDEX, "
                                       "not the same absolute beat");
            expectWithinAbsoluteError (afterRate->midiNotes[1].lengthBeats, 0.5, 1.0e-9);
            expectEquals (afterRate->midiNotes[1].velocity, 0.8f, "velocity should be untouched by the rescale");
        }

        // A single undo() must revert BOTH halves together - the Rate param
        // back to index 1 AND the pattern back to its pre-rescale beats. If
        // setSequencerRate had opened two separate transactions, this one
        // undo() would revert only one half, leaving the param and the
        // pattern disagreeing.
        controller.undo (44100.0, 512);

        const auto* afterUndo = controller.getGraphModel().getNodeDescriptor (seq);
        expect (afterUndo != nullptr, "Sequencer node should still exist after undo");
        if (afterUndo == nullptr)
            return;

        const auto rateParamAfterUndoIt = std::find_if (afterUndo->params.begin(), afterUndo->params.end(),
                                                         [] (const ParamDescriptor& p) { return p.id == SequencerProcessor::rateParamId; });
        expect (rateParamAfterUndoIt != afterUndo->params.end(), "the Rate param should still exist after undo");
        if (rateParamAfterUndoIt != afterUndo->params.end())
            expectEquals ((int) std::round (rateParamAfterUndoIt->defaultValue), 1,
                          "undo should revert the Rate param back to its default index (1)");

        expectWithinAbsoluteError (afterUndo->patternLengthBeats, 1.0, 1.0e-9,
                                   "undo should revert the pattern length back too, in the SAME undo step");
        if (afterUndo->midiNotes.size() == 2)
        {
            expectWithinAbsoluteError (afterUndo->midiNotes[0].lengthBeats, 0.125, 1.0e-9);
            expectWithinAbsoluteError (afterUndo->midiNotes[1].startBeat, 0.25, 1.0e-9);
        }
    }


    // Ctrl+Space. The audio engine applies a parked seek at its next block;
    // here applyPendingSeek() stands in for it.
    void runPauseResumeTest()
    {
        ProjectController c;
        auto& t = c.getTransportState();
        const auto beatNow = [&t] { return t.ppqAtSample (t.getSamplePosition()); };

        c.play();
        t.advance (22050 * 6);   // 6 beats at 120 bpm, 44.1kHz
        c.pause();
        expect (! c.isPlaying());
        expect (t.applyPendingSeek(), "pause parks a seek");
        expectWithinAbsoluteError (beatNow(), 6.0, 1.0e-6, "the play head stays where it paused");

        c.resume();
        t.applyPendingSeek();
        expect (c.isPlaying());
        expectWithinAbsoluteError (beatNow(), 6.0, 1.0e-6, "resume carries on from there");

        t.advance (22050 * 2);
        c.stop();
        t.applyPendingSeek();
        expectWithinAbsoluteError (beatNow(), 0.0, 1.0e-6, "a plain Stop still rewinds to bar 1");
        c.resume();
        t.applyPendingSeek();
        expectWithinAbsoluteError (beatNow(), 8.0, 1.0e-6, "resume after a plain Stop plays from where it stopped");

        c.stop();
        c.seekTransport (3.0);
        c.resume();
        t.applyPendingSeek();
        expectWithinAbsoluteError (beatNow(), 3.0, 1.0e-6, "a seek since the Stop wins");

        c.stop();
        c.stop();   // a second Stop forgets the spot
        c.resume();
        expect (! t.applyPendingSeek());
        expectWithinAbsoluteError (beatNow(), 0.0, 1.0e-6, "resume after a second Stop plays from the top");
        c.stop();
    }

};

static ProjectControllerTests projectControllerTests;

} // namespace loom
