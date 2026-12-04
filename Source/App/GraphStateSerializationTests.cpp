#include "GraphStateSerialization.h"
#include "ProjectController.h"

#include <juce_core/juce_core.h>

#include <algorithm>

namespace loom
{

/**
    Unit coverage for the graph -> JSON layer the WebView bridge hands the
    frontend. Extracted out of MainComponent, which hosts a WebView2 and
    can't be constructed headlessly, so this logic (the getGraphState
    payload and the mutation-handler topology delta) is directly testable
    against a real ProjectController.
*/
class GraphStateSerializationTests final : public juce::UnitTest
{
public:
    GraphStateSerializationTests() : juce::UnitTest ("GraphStateSerialization", "Loom") {}

    void runTest() override
    {
        beginTest ("graphStateToVar carries every node plus the graph scalars");
        {
            ProjectController controller;
            const auto state = graphwire::graphStateToVar (controller);

            expect (state.getDynamicObject() != nullptr, "state should be a JSON object");

            auto* nodes = state["nodes"].getArray();
            expect (nodes != nullptr && nodes->size() == 2,
                    "a fresh ProjectController serializes exactly its default Output + Mixer nodes");
            expect (state["edges"].isArray(), "edges should be an array");
            expect (state.hasProperty ("canUndo") && state.hasProperty ("canRedo"), "undo/redo flags present");
            expect (state.hasProperty ("tempo") && state.hasProperty ("isPlaying"), "tempo/isPlaying present");
        }

        beginTest ("topologyDeltaToVar reports exactly the node an addNode introduced");
        {
            ProjectController controller;

            const auto before = graphwire::snapshotTopology (controller);
            const auto gainId = controller.addNode (NodeKind::Gain, {});
            const auto delta = graphwire::topologyDeltaToVar (controller, before);

            auto* added = delta["addedNodes"].getArray();
            expect (added != nullptr && added->size() == 1, "exactly one added node in the delta");
            if (added != nullptr && added->size() == 1)
            {
                expect ((juce::int64) (*added)[0]["id"] == (juce::int64) gainId, "delta names the new node's id");
                expect ((*added)[0]["kind"].toString() == "gain", "delta carries the new node's kind");
            }

            expect (delta["removedNodeIds"].getArray() != nullptr && delta["removedNodeIds"].getArray()->isEmpty(),
                    "nothing removed");
            expect (delta["addedEdges"].getArray() != nullptr && delta["addedEdges"].getArray()->isEmpty(),
                    "no edges added");
            expect (delta["reparented"].getArray() != nullptr && delta["reparented"].getArray()->isEmpty(),
                    "nothing reparented");
            expect ((bool) delta["canUndo"], "an addNode leaves the graph undoable");
        }

        beginTest ("nodePatchToVar carries a wire a Mixer input removal re-pointed in place");
        {
            ProjectController controller;
            const auto mixer = controller.addNode (NodeKind::Mixer, {});
            const auto gain = controller.addNode (NodeKind::Gain, {});
            expect (controller.addMixerInput (mixer), "a third input should be added");

            PortId gainOut = 0;
            for (const auto& p : controller.getGraphModel().getNodeDescriptor (gain)->ports)
                if (p.kind == PortKind::Audio && p.direction == PortDirection::Out)
                    gainOut = p.id;

            // Input 3 is port id 5; removing input 1 renumbers it to port 3.
            const auto edgeId = controller.connectEdge (gain, gainOut, mixer, 5);
            expect (edgeId != invalidEdgeId, "Gain should wire into Mixer input 3");

            const auto before = graphwire::snapshotTopology (controller);
            expect (controller.removeMixerInput (mixer, 1), "removing input 1 should succeed");
            const auto patch = graphwire::nodePatchToVar (controller, mixer, before);

            expect ((juce::int64) patch["node"]["id"] == (juce::int64) mixer, "the patch names the Mixer");
            expect (patch["removedEdgeIds"].getArray() != nullptr && patch["removedEdgeIds"].getArray()->isEmpty(),
                    "the survivor is re-pointed, not removed");

            const auto* edges = patch["edges"].getArray();
            const auto it = edges == nullptr ? nullptr : std::find_if (edges->begin(), edges->end(),
                [edgeId] (const juce::var& e) { return (juce::int64) e["id"] == (juce::int64) edgeId; });
            expect (edges != nullptr && it != edges->end(), "the re-pointed wire comes back in `edges`");
            if (edges != nullptr && it != edges->end())
                expectEquals ((int) (*it)["toPort"], 3, "the wire now lands on the renumbered input's port id");
        }

        beginTest ("topologyDeltaToVar's updatedNodes carries survivors only, once each");
        {
            ProjectController controller;
            const auto a = controller.addNode (NodeKind::Gain, {});
            const auto b = controller.addNode (NodeKind::Gain, {});
            const auto before = graphwire::snapshotTopology (controller);

            controller.removeNode (b);
            const auto c = controller.addNode (NodeKind::Gain, {});
            const auto delta = graphwire::topologyDeltaToVar (controller, before, { a, a, b, c, 9999 });

            const auto* updated = delta["updatedNodes"].getArray();
            expect (updated != nullptr && updated->size() == 1,
                    "only a, once: removed, added and unknown ids are skipped");
            if (updated != nullptr && updated->size() == 1)
                expect ((juce::int64) (*updated)[0]["id"] == (juce::int64) a, "the updated node is a");

            const auto noIds = graphwire::topologyDeltaToVar (controller, graphwire::snapshotTopology (controller));
            expect (noIds["updatedNodes"].getArray() != nullptr && noIds["updatedNodes"].getArray()->isEmpty(),
                    "updatedNodes is always present, empty when no ids are passed");
        }

        beginTest ("an undo's delta replaces the edges it touched in place");
        {
            ProjectController controller;
            const auto lfo = controller.addNode (NodeKind::Lfo, {});
            const auto gain = controller.addNode (NodeKind::Gain, {});
            const auto paramId = controller.getGraphModel().getNodeDescriptor (gain)->params[0].id;
            const auto port = controller.setControlTarget (gain, paramId, true);
            expect (port.has_value());
            const auto edge = port.has_value() ? controller.connectEdge (lfo, 1, gain, port->id) : invalidEdgeId;
            expect (edge != invalidEdgeId);

            controller.setEdgeAmount (edge, 0.5f);
            const auto before = graphwire::snapshotTopology (controller);
            controller.undo (44100.0, 512);

            const auto& outcome = controller.getLastUndoOutcome();
            expect (! outcome.fullRebuild, "an amount undo is a fast path");
            expect (std::find (outcome.touchedEdgeIds.begin(), outcome.touchedEdgeIds.end(), edge) != outcome.touchedEdgeIds.end(),
                    "the outcome names the edge");

            const auto delta = graphwire::topologyDeltaToVar (controller, before, outcome.touchedNodeIds, outcome.touchedEdgeIds);
            const auto* removed = delta["removedEdgeIds"].getArray();
            const auto* added = delta["addedEdges"].getArray();
            expect (removed != nullptr && removed->size() == 1 && (juce::int64) (*removed)[0] == (juce::int64) edge,
                    "the touched edge goes out as removed");
            expect (added != nullptr && added->size() == 1 && (juce::int64) (*added)[0]["id"] == (juce::int64) edge,
                    "and comes back with its restored amount");
            if (added != nullptr && added->size() == 1)
                expect ((double) (*added)[0]["amount"] != 0.5, "the amount is the undone one");
        }

        beginTest ("a removal's delta carries the parent Group whose mirror knob it dropped");
        {
            // Replace-mode convertResamplerToSampler's shape: removing a node
            // that exposes a param to its Group drops the Group's mirror.
            ProjectController controller;
            const auto gain = controller.addNode (NodeKind::Gain, {});
            const auto group = controller.createGroup ({ gain }, "Group");
            const auto paramId = controller.getGraphModel().getNodeDescriptor (gain)->params.front().id;
            expect (controller.setGroupParamExposed (gain, paramId, true).has_value(), "exposing should succeed");
            expect (! controller.getGraphModel().getNodeDescriptor (group)->params.empty(),
                    "the Group should now carry a mirror knob");

            const auto ancestors = graphwire::ancestorGroupIds (controller, gain);
            const auto before = graphwire::snapshotTopology (controller);
            controller.removeNode (gain);
            const auto delta = graphwire::topologyDeltaToVar (controller, before, ancestors);

            const auto* updated = delta["updatedNodes"].getArray();
            expect (updated != nullptr && updated->size() == 1, "the Group comes back in updatedNodes");
            if (updated != nullptr && updated->size() == 1)
            {
                expect ((juce::int64) (*updated)[0]["id"] == (juce::int64) group, "the updated node is the Group");
                const auto* params = (*updated)[0]["params"].getArray();
                expect (params == nullptr || params->isEmpty(), "its fresh descriptor no longer has the mirror");
            }
        }

    }
};

static GraphStateSerializationTests graphStateSerializationTests;

} // namespace loom
