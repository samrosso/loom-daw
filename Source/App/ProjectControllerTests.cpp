#include "ProjectController.h"
#include "GraphStateSerialization.h"
#include "../Graph/ModulationRouter.h"
#include "../Graph/Render/LoomProcessorGraph.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Persistence/ProjectState.h"
#include "../Graph/TransportState.h"
#include "../Nodes/AudioSwitchProcessor.h"
#include "../Nodes/ButtonMacroButtonProcessor.h"
#include "../Nodes/DrumSynthVoice.h"
#include "../Nodes/EnvelopeProcessor.h"
#include "../Nodes/FilterProcessor.h"
#include "../Nodes/LimiterProcessor.h"
#include "../Nodes/MacroProcessor.h"
#include "../Nodes/MidiRecorderProcessor.h"
#include "../Nodes/MidiSwitchProcessor.h"
#include "../Nodes/MidiTransposeProcessor.h"
#include "../Nodes/MidiVelocityProcessor.h"
#include "../Nodes/MidiClockProcessor.h"
#include "../Nodes/MixerProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/SamplerProcessor.h"
#include "../Nodes/ScaleFitProcessor.h"
#include "../Nodes/SequencerProcessor.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <map>
#include <set>

#include <algorithm>

namespace loom
{
namespace
{
}

class ProjectControllerTests final : public juce::UnitTest
{
public:
    ProjectControllerTests() : juce::UnitTest ("ProjectController", "Loom") {}

    void runTest() override
    {
        beginTest ("addNode assigns sequential ids and builds the M2 node catalogue");
        runAddNodeTest();

        beginTest ("removeNode removes from both GraphModel and the tree, including edges");
        runRemoveNodeTest();

        beginTest ("connectEdge only touches the tree when GraphModel accepts the connection");
        runConnectEdgeTest();

        beginTest ("setParam mirrors the clamped value, not the raw input");
        runSetParamClampMirrorTest();

        beginTest ("undo/redo resync GraphModel from the tree, preserving edge ids exactly");
        runUndoRedoTest();

        beginTest ("undoing a param change keeps the same live processor");
        runUndoParamKeepsLiveProcessorTest();

        beginTest ("undo/redo keep processors through port, mod port, arm and pad Reverse changes");
        runUndoKeepsReshapedProcessorsTest();

        beginTest ("undo/redo of a wire is a delta: unrelated live processors survive, edge id is preserved");
        runUndoEdgeFastPathTest();

        beginTest ("undoing a node removal restores the node and its edge without touching other live processors");
        runUndoNodeRemoveFastPathTest();

        beginTest ("a step the per-node delta can't apply still lands via the full rebuild");
        runUndoDeltaFallbackTest();

        beginTest ("a partial rebuild keeps every untouched processor and matches a full load");
        runUndoPartialRebuildTest();

        beginTest ("removeMixerInput fully renumbers every surviving input after the removed one, "
                   "re-pointing both an audio edge and a Level's own modulation edge");
        runMixerRemoveInputTest();

        beginTest ("removeMixerInput drops the removed Level's Group mirror and re-points later ones");
        runMixerRemoveInputGroupMirrorTest();

        beginTest ("removeMacroKnob drops only the removed knob's wires and re-points later knobs' wires");
        runMacroRemoveKnobTest();

        beginTest ("Mixer mod ports never share an id with an input");
        runMixerModPortIdTest();

        beginTest ("automation lanes and MIDI mappings follow renumbered params, undoably");
        runRenumberedParamTargetsTest();

        beginTest ("output latency ignores latency that ends in other sinks");
        runOutputLatencyTest();

        beginTest ("Resampler upstream latency follows tunnels in the live graph");
        runResamplerUpstreamLatencyTest();

        beginTest ("duplicateNodes re-creates edges between duplicated nodes, as a single undo step");
        runDuplicateNodesPreservesInternalEdgesTest();

        beginTest ("a duplicated Group's knobs drive the copy, and one undo removes it");
        runDuplicateGroupTest();

        beginTest ("a duplicated AudioLoop has its track buses and track wires");
        runDuplicateAudioLoopTest();

        beginTest ("duplicateNodes can paste into a target Group or the root");
        runDuplicateIntoParentTest();

        beginTest ("grouping an exposed member drops the outer knob, undoably");
        runGroupExposedMemberTest();

        beginTest ("a loaded project never reuses a MIDI mapped node id");
        runMappedNodeIdNotReusedTest();

        beginTest ("createGroup collapses selected nodes into a Group + auto-created Group Input/Output, as one undo step");
        runCreateGroupTest();

        beginTest ("createGroup auto-creates boundary ports/cables for edges that already crossed the new group, as one undo step");
        runCreateGroupAutoWiresBoundaryEdgesTest();

        beginTest ("ungroupNode promotes a nested group's members exactly one level up, not to root, and removes its own Group Input/Output");
        runUngroupNestedTest();

        beginTest ("removeNode on a Group deletes its whole contents, nested groups included, as one undo step");
        runRemoveNodeOnGroupTest();

        beginTest ("removeNodes deletes a selection as one undo step");
        runRemoveNodesTest();

        beginTest ("newProject discards the current graph and rebuilds the same default Output+Mixer starting point as a fresh ProjectController, with tempo/dirty/currentProjectFile/undo-history all reset");
        runNewProjectTest();

        beginTest ("removeAudioLoopTrack renumbers every surviving track after the removed one and shrinks the live bus count, refusing below the one-track floor");
        runAudioLoopRemoveTrackTest();

        beginTest ("setSequencerRate rescales the whole stored pattern to match the new step length, preserving "
                   "each step's on/off state and Decay fraction, as a single undo step");
        runSetSequencerRateTest();

        beginTest ("Control API surface: clamped pitches, kind lookup, option labels, new port ids, edge kinds, depth math");
        runControlApiSurfaceTest();

        beginTest ("Drum Synth: a Type change drops old wires in one undo step; every Type renders");
        runDrumSynthTypeTest();
    }

private:

    void runAddNodeTest()
    {
        ProjectController controller;

        // Default Output and Mixer take ids 1, 2.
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
        expectEquals (mixerDesc->params.size(), (size_t) 7, "mixer should have 2 Level + 2 Mute + 2 Rec + Output Level");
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
        // Rebuild from the XML dump: tree must agree.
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

        // resetValue must keep the factory default.
        // defaultValue is the mutable current value.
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

    void runUndoRedoTest()
    {
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, {});
        const auto b = controller.addNode (NodeKind::Gain, {});
        expect (controller.canUndo(), "undo should be available after adding nodes");

        const auto edge = controller.connectEdge (a, 2, b, 1);
        expect (edge != invalidEdgeId, "connect should succeed");
        expect (controller.getGraphModel().containsEdge (edge), "GraphModel should have the edge before undo");

        controller.undo (44100.0, 512); // undoes the connect; no plugins, args unused.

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

    void runUndoKeepsReshapedProcessorsTest()
    {
        ProjectController controller;
        const auto& model = controller.getGraphModel();
        const auto saved = [&model] (NodeId id)
        { return ProjectState::nodeDescriptorToValueTree (*model.getNodeDescriptor (id)).toXmlString(); };

        // Each edit is `steps` undo steps on node `id`.
        const auto check = [&] (const juce::String& what, NodeId id, int steps, auto&& edit)
        {
            // Button Macro lives only in hidden button nodes.
            auto* live = model.getLiveProcessor (id);
            expect (live != nullptr || model.getNodeDescriptor (id)->kind == NodeKind::ButtonMacro, what + ": live");
            const auto before = saved (id);
            const auto edgesBefore = model.getAllEdges().size();
            expect (edit(), what + ": edit");
            const auto after = saved (id);
            const auto edgesAfter = model.getAllEdges().size();
            expect (before != after, what + ": the edit changed the node");

            for (int i = 0; i < steps; ++i)
            {
                controller.undo (44100.0, 512);
                expect (! controller.getLastUndoOutcome().fullRebuild, what + ": undo is partial");
            }
            expect (model.getLiveProcessor (id) == live, what + ": undo keeps the processor");
            expectEquals (saved (id), before, what + ": undo restores the node");
            expectEquals (model.getAllEdges().size(), edgesBefore, what + ": undo restores edges");

            for (int i = 0; i < steps; ++i)
                controller.redo (44100.0, 512);
            expect (model.getLiveProcessor (id) == live, what + ": redo keeps the processor");
            expectEquals (saved (id), after, what + ": redo restores the node");
            expectEquals (model.getAllEdges().size(), edgesAfter, what + ": redo restores edges");
        };

        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto lfo = controller.addNode (NodeKind::Lfo, {});
        const auto gainParam = model.getNodeDescriptor (gain)->params[0].id;
        check ("mod cable", gain, 2, [&]
        {
            const auto port = controller.setControlTarget (gain, gainParam, true);
            return port.has_value()
                   && controller.connectEdge (lfo, firstPort (*model.getNodeDescriptor (lfo), PortKind::Control, PortDirection::Out),
                                              gain, port->id)
                          != invalidEdgeId;
        });

        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        check ("Mixer input", mixer, 1, [&] { return controller.addMixerInput (mixer); });
        const auto lastInput = [&]
        {
            PortId last = 0;
            for (const auto& p : model.getNodeDescriptor (mixer)->ports)
                if (p.kind == PortKind::Audio && p.direction == PortDirection::In)
                    last = p.id;
            return last;
        };
        expect (controller.connectEdge (gain, firstPort (*model.getNodeDescriptor (gain), PortKind::Audio, PortDirection::Out),
                                        mixer, lastInput())
                != invalidEdgeId);
        check ("Mixer input removal, cable renumbered", mixer, 1, [&] { return controller.removeMixerInput (mixer, 1); });
        const auto macro = controller.addNode (NodeKind::Macro, {});
        check ("Macro knob", macro, 1, [&] { return controller.addMacroKnob (macro); });
        const auto math = controller.addNode (NodeKind::Math, {});
        check ("Math input", math, 1, [&] { return controller.addMathInput (math); });
        const auto splitter = controller.addNode (NodeKind::MidiSplitter, {});
        check ("MIDI Splitter output", splitter, 1, [&] { return controller.addMidiSplitterOutput (splitter); });
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});
        check ("Audio Loop track", audioLoop, 1, [&] { return controller.addAudioLoopTrack (audioLoop); });

        const auto buttons = controller.addNode (NodeKind::ButtonMacro, {});
        check ("Button Macro button", buttons, 1, [&] { return controller.addButtonMacroButton (buttons); });
        const auto buttonNodes = [&]
        {
            int count = 0;
            for (const auto* node : controller.getAudioProcessorGraph().getNodes())
                count += dynamic_cast<ButtonMacroButtonProcessor*> (node->getProcessor()) != nullptr ? 1 : 0;
            return count;
        };
        const auto redoneButtons = buttonNodes();
        controller.undo (44100.0, 512);
        expectEquals (buttonNodes(), redoneButtons - 1, "undo drops the hidden button node");
        controller.redo (44100.0, 512);
        expectEquals (buttonNodes(), redoneButtons, "redo brings it back");

        const auto kit = controller.addNode (NodeKind::DrumKit, {});
        check ("Drum Kit Reverse", kit, 1, [&] { return controller.setDrumPadReverse (kit, 0, true); });

        // Arming is no undo step; undo skips it.
        const auto roll = controller.addNode (NodeKind::PianoRoll, {});
        auto* rollLive = model.getLiveProcessor (roll);
        controller.setParam (gain, gainParam, 0.25f);
        controller.setParam (roll, PianoRollProcessor::armParamId, 1.0f);
        controller.undo (44100.0, 512);
        expect (model.getLiveProcessor (roll) == rollLive, "arm: the Piano Roll stays");
        expect (std::abs (model.getNodeDescriptor (gain)->params[0].defaultValue - 0.25f) > 1.0e-4f, "arm: undo reached the Gain edit");
        for (const auto& p : model.getNodeDescriptor (roll)->params)
            if (p.id == PianoRollProcessor::armParamId)
                expectEquals (p.defaultValue, 1.0f, "arm: still armed");
        controller.setParam (roll, PianoRollProcessor::armParamId, 0.0f);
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

    // Marks processors: rebuilds may reuse addresses.
    // Fresh processors always start realtime.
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

    // The partial rebuild must match a full load.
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

    static PortId firstPort (const NodeDescriptor& d, PortKind kind, PortDirection direction)
    {
        for (const auto& p : d.ports)
            if (p.kind == kind && p.direction == direction)
                return p.id;
        return 0;
    }

    void runMacroRemoveKnobTest()
    {
        ProjectController controller;
        const auto& graph = controller.getGraphModel();
        const auto macro = controller.addNode (NodeKind::Macro, {});
        expect (controller.addMacroKnob (macro) && controller.addMacroKnob (macro), "three knobs");

        std::vector<EdgeId> wires;
        for (PortId knob = 1; knob <= 3; ++knob)
        {
            const auto gain = controller.addNode (NodeKind::Gain, {});
            const auto* gainDesc = graph.getNodeDescriptor (gain);
            const auto modPort = controller.setControlTarget (gain, gainDesc->params.front().id, true);
            expect (modPort.has_value(), "the Gain param becomes a modulation target");
            wires.push_back (controller.connectEdge (macro, knob, gain, modPort->id));
            expect (wires.back() != invalidEdgeId, "knob wire connects");
        }

        expect (controller.removeMacroKnob (macro, 2), "removing knob 2 succeeds");

        expect (graph.containsEdge (wires[0]) && graph.getEdge (wires[0])->fromPort == 1, "knob 1's wire is untouched");
        expect (! graph.containsEdge (wires[1]), "knob 2's wire is dropped");
        expect (graph.containsEdge (wires[2]) && graph.getEdge (wires[2])->fromPort == 2,
                "knob 3's wire follows it to port 2");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump parses back");
        state.loadInto (fromTree);
        expect (fromTree.containsEdge (wires[2]) && fromTree.getEdge (wires[2])->fromPort == 2,
                "the re-pointed wire is persisted");
        expect (! fromTree.containsEdge (wires[1]), "the dropped wire is gone from the tree");

        controller.undo (44100.0, 512);
        expect (graph.containsEdge (wires[1]) && graph.getEdge (wires[2])->fromPort == 3, "undo restores all three");
    }

    void runMixerModPortIdTest()
    {
        const auto uniqueInputs = [] (const NodeDescriptor& d)
        {
            std::set<PortId> ids;
            size_t count = 0;
            for (const auto& p : d.ports)
                if (p.direction == PortDirection::In)
                {
                    ids.insert (p.id);
                    ++count;
                }
            return ids.size() == count;
        };

        ProjectController controller;
        const auto& graph = controller.getGraphModel();
        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        expect (controller.setControlTarget (mixer, 1, true).has_value());
        expect (controller.setControlTarget (mixer, 2, true).has_value());
        expect (controller.addMixerInput (mixer));
        expect (uniqueInputs (*graph.getNodeDescriptor (mixer)));
        const auto gain = controller.addNode (NodeKind::Gain, {});
        expect (controller.connectEdge (gain, 2, mixer, 5) != invalidEdgeId, "the new input takes audio");

        // Older projects hold mod ports at low ids.
        const auto older = controller.addNode (NodeKind::Mixer, {});
        const auto macro = controller.addNode (NodeKind::Macro, {});
        auto desc = *graph.getNodeDescriptor (older);
        desc.ports.push_back ({ 5, "Level 1 Mod", PortKind::Control, PortDirection::In, 0 });
        for (auto& p : desc.params)
            if (p.id == 1)
                p.mappedControlPort = 5;

        GraphModel model;
        model.addNode (desc);
        model.addNode (*graph.getNodeDescriptor (macro));
        const auto wire = model.connect (macro, 1, older, 5);
        expect (wire != invalidEdgeId);
        expect (model.addMixerInput (older).has_value());
        expect (uniqueInputs (*model.getNodeDescriptor (older)));
        expect (model.getEdge (wire) != nullptr && model.getEdge (wire)->toPort != 5, "the mod wire moves with its port");
    }

    void runRenumberedParamTargetsTest()
    {
        // Param id to first clip id, per lane.
        const auto lanesOf = [] (const ProjectController& c, NodeId node)
        {
            std::map<uint32_t, uint32_t> clips;
            for (const auto& lane : c.getArrangement().lanes)
                if (lane.isAutomation() && lane.nodeId == node && ! lane.clips.empty())
                    clips[lane.paramId] = lane.clips.front().id;
            return clips;
        };
        const auto mappingsOf = [] (const ProjectController& c)
        {
            std::map<uint32_t, uint32_t> params;
            for (const auto& m : c.loadPersistedMidiMappings())
                params[m.id] = m.targetParamId;
            return params;
        };

        ProjectController controller;
        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        expect (controller.addMixerInput (mixer));

        std::vector<MidiMapping> mappings;
        for (uint32_t level = 1; level <= 3; ++level)
        {
            expect (controller.setParamInArrangement (mixer, level, true));
            MidiMapping m;
            m.id = level;
            m.targetNodeId = mixer;
            m.targetParamId = level;
            mappings.push_back (m);
        }
        controller.persistMidiMappings (mappings);
        auto before = lanesOf (controller, mixer);

        expect (controller.removeMixerInput (mixer, 1));

        const std::map<uint32_t, uint32_t> lanes { { 1u, before[2] }, { 2u, before[3] } };
        const std::map<uint32_t, uint32_t> params { { 2u, 1u }, { 3u, 2u } };
        expect (lanesOf (controller, mixer) == lanes, "lanes follow their channel");
        expect (mappingsOf (controller) == params, "mappings follow their channel");

        ProjectController loaded;
        expect (loaded.loadUntitledProjectFromXml (controller.dumpProjectXml(), 44100.0, 512));
        expect (lanesOf (loaded, mixer) == lanes && mappingsOf (loaded) == params, "the tree holds both");

        controller.undo (44100.0, 512);
        expect (lanesOf (controller, mixer) == before, "one undo restores the lanes");
        expectEquals (mappingsOf (controller).size(), (size_t) 3, "and the mappings");

        const auto macro = controller.addNode (NodeKind::Macro, {});
        expect (controller.addMacroKnob (macro));
        expect (controller.setParamInArrangement (macro, 2, true));
        MidiMapping knob;
        knob.id = 4;
        knob.targetNodeId = macro;
        knob.targetParamId = 2;
        controller.persistMidiMappings ({ knob });

        expect (controller.removeMacroKnob (macro, 1));
        expect (lanesOf (controller, macro).count (1) == 1 && lanesOf (controller, macro).size() == 1);
        expect (mappingsOf (controller) == std::map<uint32_t, uint32_t> { { 4u, 1u } });
    }

    void runOutputLatencyTest()
    {
        ProjectController controller;
        const auto limiter = controller.addNode (NodeKind::Limiter, {});
        const auto follower = controller.addNode (NodeKind::EnvelopeFollower, {});
        const auto& model = controller.getGraphModel();
        auto* limiterProcessor = model.getLiveProcessor (limiter);
        expect (limiterProcessor != nullptr);
        const auto lookahead = [] (float ms) { return LimiterProcessor::lookaheadSamplesFor (ms, 44100.0); };
        limiterProcessor->prepareToPlay (44100.0, 512);

        expect (controller.setParamInArrangement (limiter, LimiterProcessor::lookaheadParamId, true), "latency param");
        expectEquals (limiterProcessor->getLatencySamples(), lookahead (LimiterProcessor::maxLookaheadMs), "a lane reserves");
        controller.setParam (limiter, LimiterProcessor::lookaheadParamId, 5.0f);
        expectEquals (limiterProcessor->getLatencySamples(), lookahead (LimiterProcessor::maxLookaheadMs), "edits keep it");
        expect (controller.setParamInArrangement (limiter, LimiterProcessor::lookaheadParamId, false));
        expectEquals (limiterProcessor->getLatencySamples(), lookahead (5.0f), "removal releases");

        expect (controller.setParamInArrangement (limiter, LimiterProcessor::ceilingParamId, true));
        expect (controller.connectEdge (limiter, firstPort (*model.getNodeDescriptor (limiter), PortKind::Audio, PortDirection::Out),
                                        follower, firstPort (*model.getNodeDescriptor (follower), PortKind::Audio, PortDirection::In))
                != invalidEdgeId);

        auto& graph = controller.getAudioProcessorGraph();
        graph.prepareToPlay (44100.0, 512);
        expect (graph.getRenderer().getLatencySamples() > 0);
        expectEquals (graph.getRenderer().getOutputLatencySamples(), 0);
        graph.releaseResources();
    }

    void runResamplerUpstreamLatencyTest()
    {
        ProjectController controller;
        auto& graph = controller.getGraphModel();
        const auto limiter = controller.addNode (NodeKind::Limiter, {});
        const auto tunnelIn = controller.addNode (NodeKind::TunnelIn, {});
        const auto tunnelOut = controller.addNode (NodeKind::TunnelOut, {});
        const auto resampler = controller.addNode (NodeKind::Resampler, {});

        auto* limiterProcessor = graph.getLiveProcessor (limiter);
        expect (limiterProcessor != nullptr, "limiter is live");
        limiterProcessor->prepareToPlay (44100.0, 512);
        const int latency = limiterProcessor->getLatencySamples();
        expect (latency > 0, "the limiter's lookahead adds latency");

        expect (controller.setTunnelChannel (tunnelIn, "x") && controller.setTunnelChannel (tunnelOut, "x"),
                "both tunnels join channel x");

        const auto port = [&] (NodeId id, PortDirection direction)
        { return firstPort (*graph.getNodeDescriptor (id), PortKind::Audio, direction); };

        expect (controller.connectEdge (limiter, port (limiter, PortDirection::Out), tunnelIn, port (tunnelIn, PortDirection::In))
                != invalidEdgeId);
        expect (controller.connectEdge (tunnelOut, port (tunnelOut, PortDirection::Out), resampler,
                                        port (resampler, PortDirection::In))
                != invalidEdgeId);

        expectEquals (graph.getUpstreamAudioLatencySamples (resampler), latency, "latency crosses the tunnel");
    }

    // Mixer removal renumbers all later survivors.
    // Audio and Level "mod" edges must survive, re-pointed.
    void runMixerRemoveInputTest()
    {
        ProjectController controller;
        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        expect (controller.addMixerInput (mixer), "third input (port id 5, Level id 3, Mute id muteParamBase+3)");

        const auto gainA = controller.addNode (NodeKind::Gain, {});
        const auto gainC = controller.addNode (NodeKind::Gain, {});
        const auto macro = controller.addNode (NodeKind::Macro, {});   // one Control Out at port id 1

        // Audio into 1 and 3, mod into Level 2.
        // Removing 2 re-points 3 and drops 2's.
        const auto edgeIn1 = controller.connectEdge (gainA, 2, mixer, 1);
        const auto edgeIn3 = controller.connectEdge (gainC, 2, mixer, 5);
        expect (edgeIn1 != invalidEdgeId && edgeIn3 != invalidEdgeId, "wiring audio into inputs 1 and 3 should succeed");

        const auto modPort = controller.setControlTarget (mixer, 2, true);   // Level 2's own mod port
        expect (modPort.has_value(), "enabling modulation on Level 2 should succeed");
        const auto edgeMod = controller.connectEdge (macro, 1, mixer, modPort->id);
        expect (edgeMod != invalidEdgeId, "wiring the Macro's Control Out into Level 2's mod port should succeed");
        expect (controller.setControlTarget (mixer, 3, true).has_value(), "a survivor's mod port must not be duplicated");

        expect (controller.removeMixerInput (mixer, 3), "removing input 2 (port id 3) should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (mixer);
        auto countAudioIn = [] (const NodeDescriptor& d)
        {
            return (int) std::count_if (d.ports.begin(), d.ports.end(), [] (const PortDescriptor& p)
            { return p.kind == PortKind::Audio && p.direction == PortDirection::In; });
        };
        expectEquals (countAudioIn (*desc), 2, "should be down to 2 inputs");
        expectEquals (desc->params.size(), (size_t) 7, "back down to 2 Level + 2 Mute + 2 Rec + Output Level");

        // Input 1 keeps its id and name.
        const auto port1 = std::find_if (desc->ports.begin(), desc->ports.end(),
                                         [] (const PortDescriptor& p)
                                         { return p.kind == PortKind::Audio && p.direction == PortDirection::In && p.id == 1; });
        expect (port1 != desc->ports.end() && port1->name == "Audio In 1", "input 1 keeps both its id and its name");

        // Old input 3 renumbers to 2: id and name.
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

        // Survivor's edge must be re-pointed, not dropped.
        expect (controller.getGraphModel().containsEdge (edgeIn3), "the survivor's audio edge must still exist");
        const auto* survivorEdge = controller.getGraphModel().getEdge (edgeIn3);
        expect (survivorEdge != nullptr && survivorEdge->toPort == 3,
               "the survivor's audio edge must be re-pointed at the new port id 3, not left at the old id 5");
        expect (controller.getGraphModel().containsEdge (edgeIn1), "input 1's own unrelated edge must be untouched");

        // The removed input's mod edge is dropped.
        expect (! controller.getGraphModel().containsEdge (edgeMod),
               "the removed input's own Control mod edge must be dropped");
        expect (std::none_of (desc->ports.begin(), desc->ports.end(),
                              [&] (const PortDescriptor& p) { return p.id == modPort->id; }),
                "the removed Level's mod port must go with it");
        std::set<PortId> uniquePortIds;
        for (const auto& p : desc->ports)
            uniquePortIds.insert (p.id);
        expectEquals (uniquePortIds.size(), desc->ports.size(), "no port may be listed twice");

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

        // A Mixer keeps at least minInputs.
        expect (! controller.removeMixerInput (mixer, 1), "removing below the 2-input floor must be refused");
        expectEquals (countAudioIn (*controller.getGraphModel().getNodeDescriptor (mixer)), 2,
                      "a refused removal must not have changed anything");

        expect (! controller.removeMixerInput (mixer, 99), "an unknown port id must be refused");
        expect (! controller.removeMixerInput (gainA, 1), "a non-Mixer node must be refused");
    }

    void runMixerRemoveInputGroupMirrorTest()
    {
        ProjectController controller;
        const auto& graph = controller.getGraphModel();
        const auto mixer = controller.addNode (NodeKind::Mixer, {});
        expect (controller.addMixerInput (mixer), "third input");
        const auto group = controller.createGroup ({ mixer }, "Group");
        expect (group != invalidNodeId, "the Mixer is grouped");

        const auto mirror2 = controller.setGroupParamExposed (mixer, 2, true);
        const auto mirror3 = controller.setGroupParamExposed (mixer, 3, true);
        expect (mirror2.has_value() && mirror3.has_value(), "Levels 2 and 3 get Group mirrors");

        // Mirror id to source param id.
        const auto mirrorsOf = [&] (const GraphModel& g)
        {
            std::map<uint32_t, uint32_t> sources;
            for (const auto& p : g.getNodeDescriptor (group)->params)
                if (p.groupExposedFromNode == mixer && p.groupExposedFromParam.has_value())
                    sources[p.id] = *p.groupExposedFromParam;
            return sources;
        };

        expect (controller.removeMixerInput (mixer, 3), "removing input 2 succeeds");

        const std::map<uint32_t, uint32_t> expected { { mirror3->id, 2u } };
        expect (mirrorsOf (graph) == expected, "Level 2's mirror goes, Level 3's follows it to id 2");

        GraphModel fromTree;
        ProjectState state;
        expect (state.fromXmlString (controller.dumpProjectXml()), "dump parses back");
        state.loadInto (fromTree);
        expect (mirrorsOf (fromTree) == expected, "the tree holds the same mirrors");

        controller.undo (44100.0, 512);
        const std::map<uint32_t, uint32_t> restored { { mirror2->id, 2u }, { mirror3->id, 3u } };
        expect (mirrorsOf (graph) == restored, "one undo restores both mirrors");
    }

    void runDuplicateNodesPreservesInternalEdgesTest()
    {
        // Regression: batch duplicates must keep internal edges.
        ProjectController controller;
        const auto a = controller.addNode (NodeKind::Gain, { 0.0f, 0.0f });
        const auto b = controller.addNode (NodeKind::Gain, { 100.0f, 0.0f });
        const auto outsider = controller.addNode (NodeKind::Gain, { 200.0f, 0.0f });

        const auto internalEdge = controller.connectEdge (a, 2, b, 1);           // a to b audio.
        const auto externalEdge = controller.connectEdge (b, 2, outsider, 1);    // b to outsider.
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
                foundStrayExternalEdge = true; // wired to the ORIGINAL outsider, which is wrong.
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

    void runDuplicateGroupTest()
    {
        const auto sample = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getNonexistentChildFile ("LoomDuplicateTest", ".wav");
        {
            std::unique_ptr<juce::OutputStream> stream = sample.createOutputStream();
            juce::WavAudioFormat wav;
            juce::AudioBuffer<float> audio (1, 64);
            audio.clear();
            auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (44100.0)
                                                           .withNumChannels (1).withBitsPerSample (16));
            expect (writer != nullptr && writer->writeFromAudioSampleBuffer (audio, 0, 64));
        }

        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto sampler = controller.addNode (NodeKind::Sampler, {});
        expect (controller.loadSample (sampler, sample));
        const auto group = controller.createGroup ({ gain, sampler }, "Group");
        const auto mirror = controller.setGroupParamExposed (gain, 1, true);
        expect (group != invalidNodeId && mirror.has_value());
        if (! mirror.has_value())
            return;

        const auto& graph = controller.getGraphModel();
        const auto nodesBefore = graph.getAllNodes().size();
        const auto copy = controller.duplicateNode (group, {}, 44100.0, 512);

        NodeId gainCopy = invalidNodeId;
        for (const auto& [id, desc] : graph.getAllNodes())
            if (desc.parentGroupId == copy && desc.kind == NodeKind::Gain)
                gainCopy = id;
        expect (gainCopy != invalidNodeId);
        if (gainCopy == invalidNodeId)
            return;

        const auto gainOf = [&graph] (NodeId id) { return graph.getNodeDescriptor (id)->params.front().defaultValue; };
        const auto originalValue = gainOf (gain);
        controller.setParam (copy, mirror->id, -6.0f);
        expectEquals (gainOf (gainCopy), -6.0f, "the copy's knob drives the copied member");
        expectEquals (gainOf (gain), originalValue, "the original member is untouched");

        controller.undo (44100.0, 512);
        controller.undo (44100.0, 512);
        expectEquals (graph.getAllNodes().size(), nodesBefore, "one undo removes the whole copy");

        sample.deleteFile();
    }

    void runDuplicateAudioLoopTest()
    {
        ProjectController controller;
        const auto loop = controller.addNode (NodeKind::AudioLoop, {});
        expect (controller.addAudioLoopTrack (loop));
        const auto gain = controller.addNode (NodeKind::Gain, {});
        expect (controller.connectEdge (loop, 101, gain, 1) != invalidEdgeId);

        const auto newIds = controller.duplicateNodes ({ loop, gain }, {}, 44100.0, 512);
        expectEquals (newIds.size(), (size_t) 2);
        if (newIds.size() != 2)
            return;

        auto* live = dynamic_cast<AudioLoopProcessor*> (controller.getGraphModel().getLiveProcessor (newIds[0]));
        expect (live != nullptr && live->getBusCount (false) == 3, "master plus two track buses");

        bool wired = false;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
            wired = wired || (edge.fromNode == newIds[0] && edge.fromPort == 101 && edge.toNode == newIds[1]);
        expect (wired, "the second track's wire is copied");
    }

    void runDuplicateIntoParentTest()
    {
        ProjectController controller;
        const auto group = controller.createEmptyGroup ({}, invalidNodeId);
        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto& graph = controller.getGraphModel();

        const auto inside = controller.duplicateNodes ({ gain }, {}, 44100.0, 512, group);
        expect (inside.size() == 1 && graph.getNodeDescriptor (inside[0])->parentGroupId == group);
        if (inside.size() != 1)
            return;

        const auto atRoot = controller.duplicateNodes ({ inside[0] }, {}, 44100.0, 512, invalidNodeId);
        expect (atRoot.size() == 1 && graph.getNodeDescriptor (atRoot[0])->parentGroupId == invalidNodeId);

        expect (controller.duplicateNodes ({ group }, {}, 44100.0, 512, group).empty(), "no paste into itself");
        expect (controller.duplicateNodes ({ gain }, {}, 44100.0, 512, gain).empty(), "parent must be a Group");
    }

    void runGroupExposedMemberTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto outer = controller.createGroup ({ gain }, "Outer");
        expect (controller.setGroupParamExposed (gain, 1, true).has_value());

        const auto inner = controller.createGroup ({ gain }, "Inner");
        const auto& graph = controller.getGraphModel();
        expect (inner != invalidNodeId && graph.getNodeDescriptor (outer)->params.empty());
        expect (! graph.getNodeDescriptor (gain)->params.front().exposedToGroup);

        controller.undo (44100.0, 512);
        expect (! graph.containsNode (inner));
        expectEquals (graph.getNodeDescriptor (outer)->params.size(), (size_t) 1);
        expect (graph.getNodeDescriptor (gain)->params.front().exposedToGroup);
    }

    void runMappedNodeIdNotReusedTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});
        MidiMapping mapping;
        mapping.id = 1;
        mapping.targetNodeId = gain;
        mapping.targetParamId = 1;
        controller.persistMidiMappings ({ mapping });
        controller.removeNode (gain);

        expect (controller.loadUntitledProjectFromXml (controller.dumpProjectXml(), 44100.0, 512));
        expect (controller.addNode (NodeKind::Gain, {}) != gain);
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
        // Regression: grouping must not leave crossing edges
        // live but invisible. Group ports replace them.
        ProjectController controller;
        const auto src = controller.addNode (NodeKind::Gain, {});
        const auto member = controller.addNode (NodeKind::Gain, {});
        const auto dst = controller.addNode (NodeKind::Gain, {});

        const auto crossingIn = controller.connectEdge (src, 2, member, 1);     // src to member.
        const auto crossingOut = controller.connectEdge (member, 2, dst, 1);    // member to dst.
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

        const auto regrouped = controller.createGroup ({ member }, "Group");
        expect (controller.ungroupNode (regrouped), "ungrouping should succeed");
        expect (findEdge (src, 2, member, 1) && findEdge (member, 2, dst, 1),
               "ungroup should rejoin the boundary cables into direct edges");
        expectEquals (controller.getGraphModel().getAllEdges().size(), (size_t) 3,
                     "ungroup should leave no extra edges behind");

        const auto member2 = controller.addNode (NodeKind::Gain, {});
        controller.connectEdge (src, 2, member2, 1);
        const auto fanGroup = controller.createGroup ({ member, member2 }, "Group");

        NodeId fanInput = invalidNodeId, fanOutput = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
        {
            if (desc.parentGroupId != fanGroup)
                continue;
            if (desc.kind == NodeKind::GroupInput) fanInput = id;
            if (desc.kind == NodeKind::GroupOutput) fanOutput = id;
        }

        const auto& fanInPorts = controller.getGraphModel().getNodeDescriptor (fanInput)->ports;
        expectEquals ((int) fanInPorts.size(), 1, "one source feeding two members should share one Group port");
        const auto fanInPort = fanInPorts[0].id;
        const auto fanOutPort = controller.getGraphModel().getNodeDescriptor (fanOutput)->ports[0].id;
        expectEquals ((int) fanInPort, (int) fanOutPort, "Input and Output number their ports separately");

        expect (controller.removeGroupPort (fanInput, fanInPort), "removing a Group Input port should succeed");
        expect (findEdge (fanGroup, fanOutPort, dst, 1),
               "removing an input port must keep the output port that shares its id");
        expectEquals ((int) controller.getGraphModel().getNodeDescriptor (fanGroup)->ports.size(), 1,
                     "only the input mirror should leave the Group");

        EdgeId boundaryOut = invalidEdgeId;
        for (const auto& [id, edge] : controller.getGraphModel().getAllEdges())
            if (edge.fromNode == fanGroup)
                boundaryOut = id;

        expect (controller.removeGroupPort (fanOutput, fanOutPort), "removing a Group Output port should succeed");
        expect (! controller.getGraphModel().containsEdge (boundaryOut), "the port's boundary wire should drop");
        expect (! controller.dumpProjectXml().contains ("edgeId=\"" + juce::String (boundaryOut) + "\""),
               "the dropped wire must leave the saved tree too");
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

        NodeId outerInput = invalidNodeId;
        for (const auto& [id, desc] : controller.getGraphModel().getAllNodes())
            if (desc.parentGroupId == outerGroup && desc.kind == NodeKind::GroupInput)
                outerInput = id;

        const auto regrouped = controller.createGroup ({ c, outerInput }, "Again");
        expect (regrouped != invalidNodeId, "grouping inside a Group should succeed");
        expectEquals (controller.getGraphModel().getNodeDescriptor (regrouped)->parentGroupId, outerGroup,
                     "a Group made inside a Group must stay inside it");
        expectEquals (controller.getGraphModel().getNodeDescriptor (outerInput)->parentGroupId, outerGroup,
                     "a selected Group Input must stay with its own Group");

        const auto stray = controller.addNode (NodeKind::Gain, {});
        expect (controller.createGroup ({ c, stray }, "Mixed") == invalidNodeId,
               "members from different Groups must be refused");
    }

    void runRemoveNodeOnGroupTest()
    {
        // Deleting a Group deletes its contents recursively.
        // No survivor may keep a dangling parentGroupId.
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

    void runRemoveNodesTest()
    {
        ProjectController controller;
        const auto gain = controller.addNode (NodeKind::Gain, {});
        const auto pan = controller.addNode (NodeKind::Pan, {});
        controller.connectEdge (gain, 2, pan, 1);

        const auto edgesBefore = controller.getGraphModel().getAllEdges().size();

        controller.removeNodes ({ gain, pan });
        expect (! controller.getGraphModel().containsNode (gain));
        expect (! controller.getGraphModel().containsNode (pan));

        controller.undo (44100.0, 512);
        expect (controller.getGraphModel().containsNode (gain));
        expect (controller.getGraphModel().containsNode (pan));
        expectEquals (controller.getGraphModel().getAllEdges().size(), edgesBefore);
    }

    void runNewProjectTest()
    {
        ProjectController controller;

        // State that newProject() must discard.
        const auto gain = controller.addNode (NodeKind::Gain, { 10.0f, 20.0f });
        const auto pan = controller.addNode (NodeKind::Pan, { 30.0f, 40.0f });
        controller.connectEdge (gain, 2, pan, 1);
        controller.setTempo (140.0);
        expect (controller.canUndo(), "sanity check - the setup above should have left undo history");
        expect (controller.isDirty(), "sanity check - the setup above should have left the project dirty");

        controller.newProject (135.0);

        // canUndo() is true from default node creation.
        // The discarded history is gone.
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

        // Same defaults as the constructor.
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

        // The discarded project must never be reachable.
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

    // removeBus() only drops the trailing bus.
    // Removing a middle track renumbers ports and buses.
    void runAudioLoopRemoveTrackTest()
    {
        ProjectController controller;
        const auto audioLoop = controller.addNode (NodeKind::AudioLoop, {});
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 2 tracks");
        expect (controller.addAudioLoopTrack (audioLoop), "growing to 3 tracks");

        const auto gainA = controller.addNode (NodeKind::Gain, {});
        const auto gainC = controller.addNode (NodeKind::Gain, {});

        // Wire tracks 1 and 3; track 2 stays unwired.
        const auto edgeTrack1 = controller.connectEdge (audioLoop, 100, gainA, 1);
        const auto edgeTrack3 = controller.connectEdge (audioLoop, 102, gainC, 1);
        expect (edgeTrack1 != invalidEdgeId && edgeTrack3 != invalidEdgeId, "wiring both surviving tracks' outputs should succeed");

        expect (controller.removeAudioLoopTrack (audioLoop, 101), "removing track 2 (port 101) should succeed");

        const auto* desc = controller.getGraphModel().getNodeDescriptor (audioLoop);
        expectEquals (desc->audioLoopTracks.size(), (size_t) 2, "should be down to 2 tracks");

        // Old track 3 renumbers to port 101.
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

        // An AudioLoop keeps at least one track.
        expect (controller.removeAudioLoopTrack (audioLoop, 101), "removing the second remaining track should succeed, leaving exactly one");
        expectEquals (controller.getGraphModel().getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 1);

        expect (! controller.removeAudioLoopTrack (audioLoop, 100), "removing the last remaining track must be refused");
        expectEquals (controller.getGraphModel().getNodeDescriptor (audioLoop)->audioLoopTracks.size(), (size_t) 1,
                      "a refused removal must not have changed anything");

        expect (! controller.removeAudioLoopTrack (audioLoop, 999), "an unknown port id must be refused");
        expect (! controller.removeAudioLoopTrack (gainA, 1), "a non-AudioLoop node must be refused");
    }

    // setSequencerRate must rescale the whole pattern.
    // That's ProjectController's job, so tested here.
    void runSetSequencerRateTest()
    {
        ProjectController controller;
        const auto seq = controller.addNode (NodeKind::Sequencer, { 0.0f, 0.0f });

        // Steps at beats 0 and 0.25, half Decay.
        controller.setSequencerSteps (seq, { { 60, 0.0, 0.125, 1.0f }, { 60, 0.25, 0.125, 0.8f } }, 1.0);

        controller.setSequencerRate (seq, 3);   // 1.0 beat/step, ratio 4.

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

        // One undo reverts param and pattern together.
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

    void runControlApiSurfaceTest()
    {
        ProjectController controller;

        const auto seq = controller.addNode (NodeKind::Sequencer, { 0.0f, 0.0f });
        expectEquals (controller.setSequencerSteps (seq, { { 0, 0.0, 0.25, 1.0f }, { 60, 0.25, 0.25, 1.0f },
                                                           { 120, 0.5, 0.25, 1.0f } }, 1.0), 2);
        if (const auto* d = controller.getGraphModel().getNodeDescriptor (seq); d != nullptr && d->midiNotes.size() == 3)
        {
            expectEquals (d->midiNotes[0].pitch, 24);
            expectEquals (d->midiNotes[2].pitch, 96);
        }

        expect (nodeKindFromWireName ("PianoRoll") == NodeKind::PianoRoll, "kind lookup ignores case");
        expect (! nodeKindFromWireName ("nope").has_value());
        expect (creatableWireNames().contains ("midiSwitch"));

        runOptionLabelCoverage();
        runWireSchemaSync();
        runNewPortIdAndEdgeKinds();

        expectWithinAbsoluteError (modulationContribution (1.0f, 1.0f, false, { -1.0f, 1.0f }, { 0.0f, 100.0f }, false),
                                   50.0f, 1.0e-4f, "bipolar halves the span");
        expectWithinAbsoluteError (modulationContribution (1.0f, 1.0f, true, { -1.0f, 1.0f }, { 0.0f, 100.0f }, false),
                                   100.0f, 1.0e-4f, "unipolar uses the full span");
        expectWithinAbsoluteError (modulationContribution (1.0f, 1.0f, false, { -1.0f, 1.0f }, { 20.0f, 20000.0f }, true),
                                   0.5f, 1.0e-4f, "log targets add a knob fraction");
        expectWithinAbsoluteError (applyModulationSum (200.0f, 0.5f, { 20.0f, 20000.0f }, true),
                                   20.0f * std::pow (10.0f, 2.5f), 1.0f, "200 Hz is fraction 1/3; plus 0.5 is 10^2.5 * 20");
        expectWithinAbsoluteError (paramValueToFraction (20000.0f * 0.03162277660168379f, { 0.0f, 20000.0f }, true),
                                   0.0f, 1.0e-4f, "a zero-based log range starts at rangeEnd * 0.0316");
    }

    // Every exposed stepped choice is named, and counts match.
    void runOptionLabelCoverage()
    {
        const std::set<juce::String> numeric { "math:Steps", "noiseModulator:Octaves", "oscillator:Unison Voices",
                                               "oscillator:Voices", "oscillator:Bend Range", "sequencer:Octave",
                                               "arpeggiator:Octaves" };
        for (const auto& wireName : creatableWireNames())
        {
            NodeDescriptor d;
            d.kind = *nodeKindFromWireName (wireName);
            if (const auto build = nodeKindTraits (d.kind).buildDescriptor)
                build (d);
            applyDerivedParamFlags (d);

            for (const auto& p : d.params)
            {
                const auto key = wireName + ":" + p.name;
                const auto span = juce::roundToInt (p.range.getLength());
                if (! p.optionLabels.isEmpty())
                    expectEquals (p.optionLabels.size(), span + 1, key + " label count");
                else if (p.exposed && p.stepped && span >= 2)
                    expect (numeric.count (key) != 0, key + " has no option labels");
            }
        }
    }

    // Quoted members of a one-line or multi-line TS union.
    static std::set<juce::String> tsUnionMembers (const juce::String& ts, const juce::String& header)
    {
        std::set<juce::String> members;
        bool inUnion = false;
        for (const auto& raw : juce::StringArray::fromLines (ts))
        {
            auto line = raw.trim();
            if (! inUnion && line.startsWith (header))
            {
                inUnion = true;
                line = line.fromFirstOccurrenceOf (header, false, false).trim();
            }
            if (! inUnion || line.startsWith ("//"))
                continue;

            for (auto rest = line; rest.contains ("\"");)
            {
                members.insert (rest.fromFirstOccurrenceOf ("\"", false, false).upToFirstOccurrenceOf ("\"", false, false));
                rest = rest.fromFirstOccurrenceOf ("\"", false, false).fromFirstOccurrenceOf ("\"", false, false);
            }
            if (line.endsWith (";"))
                break;
        }
        return members;
    }

    // types.ts is hand-synced. Skipped in LOOM_SHIP builds.
    void runWireSchemaSync()
    {
       #ifdef LOOM_UI_SRC_DIR
        const auto ts = juce::File (LOOM_UI_SRC_DIR).getChildFile ("types.ts").loadFileAsString();
        expect (ts.isNotEmpty(), "ui/src/types.ts not readable");
        if (ts.isEmpty())
            return;

        std::set<juce::String> cppKinds { "unknown" };
        for (int k = 0; k < nodeKindCount; ++k)
            if (const auto* name = nodeKindTraits (static_cast<NodeKind> (k)).wireName)
                cppKinds.insert (name);

        const auto tsKinds = tsUnionMembers (ts, "export type NodeKind =");
        for (const auto& k : cppKinds)
            expect (tsKinds.count (k) != 0, "types.ts NodeKind lacks \"" + k + "\"");
        for (const auto& k : tsKinds)
            expect (cppKinds.count (k) != 0, "types.ts NodeKind has \"" + k + "\", which no C++ kind sends");

        std::set<juce::String> cppFormats;
        for (const auto format : { NodeDescriptor::Format::VST3, NodeDescriptor::Format::CLAP })
        {
            NodeDescriptor d;
            d.pluginFormat = format;
            juce::DynamicObject obj;
            nodeKindTraits (NodeKind::PluginInstance).writeBridgeState (d, obj, false);
            cppFormats.insert (obj.getProperty ("pluginFormat").toString());
        }
        expect (tsUnionMembers (ts, "pluginFormat?:") == cppFormats, "types.ts pluginFormat differs from C++");
       #endif
    }

    void runNewPortIdAndEdgeKinds()
    {
        ProjectController controller;
        const auto mixer = controller.addNode (NodeKind::Mixer, { 0.0f, 0.0f });
        const auto portsBefore = graphwire::portIdsOf (controller, mixer);
        expect (controller.addMixerInput (mixer));
        auto patch = graphwire::nodePatchToVar (controller, mixer, graphwire::snapshotTopology (controller));
        graphwire::addNewPortId (patch, controller, mixer, portsBefore);
        expectEquals (static_cast<int> (patch.getProperty ("newPortId", 0)), 5, "input 3 is port 5");

        const auto seq = controller.addNode (NodeKind::Sequencer, { 0.0f, 0.0f });
        const auto osc = controller.addNode (NodeKind::Oscillator, { 0.0f, 0.0f });
        const auto lfo = controller.addNode (NodeKind::Lfo, { 0.0f, 0.0f });
        const auto port = [&controller] (NodeId id, PortKind kind, PortDirection direction)
        {
            for (const auto& p : controller.getGraphModel().getNodeDescriptor (id)->ports)
                if (p.kind == kind && p.direction == direction)
                    return p.id;
            return PortId {};
        };

        const auto midi = controller.connectEdge (seq, port (seq, PortKind::Midi, PortDirection::Out),
                                                  osc, port (osc, PortKind::Midi, PortDirection::In));
        const auto audio = controller.connectEdge (osc, port (osc, PortKind::Audio, PortDirection::Out), mixer, 1);
        const auto target = controller.setControlTarget (mixer, 1, true);
        expect (target.has_value());
        const auto control = target ? controller.connectEdge (lfo, port (lfo, PortKind::Control, PortDirection::Out),
                                                              mixer, target->id)
                                    : invalidEdgeId;

        std::map<EdgeId, PortKind> kinds;
        for (const auto& meter : controller.pollEdgeMeters())
            kinds[meter.edgeId] = meter.kind;
        expect (kinds[midi] == PortKind::Midi, "sequencer edge is MIDI");
        expect (kinds[audio] == PortKind::Audio, "oscillator edge is audio");
        expect (kinds[control] == PortKind::Control, "LFO edge is control");
    }

    void runDrumSynthTypeTest()
    {
        namespace ds = drumsynth;
        ProjectController controller;
        const auto synth = controller.addNode (NodeKind::DrumSynth, {});
        const auto macro = controller.addNode (NodeKind::Macro, {});

        const auto kickPitch = ds::soundParamId ((int) ds::DrumType::Kick, 0);
        const auto modPort = controller.setControlTarget (synth, kickPitch, true);
        expect (modPort.has_value(), "Kick Pitch takes a mod port");
        const auto wire = modPort ? controller.connectEdge (macro, 1, synth, modPort->id) : invalidEdgeId;
        expect (wire != invalidEdgeId, "Macro wires into Kick Pitch");

        const auto valueOf = [&] (uint32_t paramId)
        {
            const auto* d = controller.getGraphModel().getNodeDescriptor (synth);
            for (const auto& p : d->params)
                if (p.id == paramId)
                    return p.defaultValue;
            return -1.0f;
        };
        const auto exposedOf = [&] (uint32_t paramId)
        {
            const auto* d = controller.getGraphModel().getNodeDescriptor (synth);
            for (const auto& p : d->params)
                if (p.id == paramId)
                    return p.exposed;
            return false;
        };

        const auto hat = (int) ds::DrumType::Hat;
        expect (controller.setDrumSynthType (synth, hat));
        expectEquals ((int) valueOf (ds::typeParamId), hat);
        expectEquals ((int) valueOf (ds::rootParamId), ds::typeSpecs[(size_t) hat].root);
        expect (! controller.getGraphModel().containsEdge (wire), "the old Type's wire is dropped");
        expect (exposedOf (ds::soundParamId (hat, 0)) && ! exposedOf (kickPitch), "exposure follows the Type");

        controller.undo (44100.0, 512);
        expectEquals ((int) valueOf (ds::typeParamId), (int) ds::DrumType::Kick, "one undo restores the Type");
        expect (controller.getGraphModel().containsEdge (wire), "the same undo restores the wire");

        for (int t = 0; t < ds::numTypes; ++t)
        {
            expect (controller.setDrumSynthType (synth, t) || t == 0);
            const auto preview = controller.renderDrumSynthPreview (synth, 44100.0);
            float peak = 0.0f;
            bool finite = ! preview.empty();
            for (auto s : preview)
            {
                finite = finite && std::isfinite (s);
                peak = std::max (peak, std::abs (s));
            }
            expect (finite && peak > 0.05f && peak <= 1.0f,
                    juce::String (ds::typeSpecs[(size_t) t].name) + " renders finite and audible, peak "
                        + juce::String (peak));
            expect (std::abs (preview.back()) < 1.0e-3f, "the tail decays out");

            // Live hits reseed the noise, so sweep seeds.
            ds::Knobs knobs {};
            const auto& spec = ds::typeSpecs[(size_t) t];
            for (int i = 0; i < spec.numKnobs; ++i)
                knobs[(size_t) i] = spec.knobs[(size_t) i].defaultValue;
            float worst = 0.0f;
            uint32_t seed = 1;
            for (int hit = 0; hit < 256; ++hit)
            {
                seed = seed * 1664525u + 1013904223u;
                for (auto s : ds::renderPreview ((ds::DrumType) t, knobs, 44100.0f, 4.0f, seed))
                    worst = std::max (worst, std::abs (s));
            }
            expect (worst < 1.0f, juce::String (spec.name) + " stays under 0 dBFS on every seed, worst "
                                      + juce::String (juce::Decibels::gainToDecibels (worst), 2) + " dB");
        }
    }
};

static ProjectControllerTests projectControllerTests;

} // namespace loom
