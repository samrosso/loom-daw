#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace loom
{

class ProjectController;

// Graph -> JSON layer for the C++/JS bridge. Lives here rather than as
// bridge-module private methods so it is unit-testable: MainComponent hosts a
// juce::WebBrowserComponent and can't be constructed headlessly, but this
// only needs a const ProjectController. BridgeModule keeps one-line wrappers
// over these (snapshotGraphTopology / graphDeltaToVar / nodeDescriptorToVar).
namespace graphwire
{
    // One node's descriptor as the frontend's NodeDescriptor shape. `crashed`
    // is passed in (rather than read from the controller) so the pure
    // field-copy stays trivially testable; callers pass
    // controller.hasPluginCrashed(id) for a sandboxed plugin node, false
    // otherwise.
    juce::var nodeDescriptorToVar (const NodeDescriptor& d, bool crashed);

    juce::var edgeToVar (const Edge& e);

    // The bridge string for a NodeKind, the frontend's NodeKind union.
    juce::String nodeKindName (NodeKind kind);

    // The full getGraphState() payload: { nodes, edges, canUndo, canRedo,
    // tempo, isPlaying }.
    juce::var graphStateToVar (const ProjectController& controller);

    // node ids + each one's parentGroupId, and edge ids — captured before a
    // mutation so topologyDeltaToVar() can diff against the after state.
    // Deliberately never a node's params (that walk is what makes a full
    // getGraphState() expensive on a heavy-plugin graph).
    struct TopologySnapshot
    {
        std::unordered_map<NodeId, NodeId> nodeParents;
        std::unordered_set<EdgeId> edgeIds;
    };

    TopologySnapshot snapshotTopology (const ProjectController& controller);

    // Diffs the current graph against `before` into { addedNodes, addedEdges,
    // removedNodeIds, removedEdgeIds, reparented } plus the same canUndo/
    // canRedo/tempo/isPlaying scalars graphStateToVar carries. Full
    // descriptors only for genuinely new nodes/edges. `updatedNodeIds` adds
    // an `updatedNodes` array: fresh descriptors of surviving nodes the
    // mutation edited in place (an ancestor Group whose exposed-param mirror
    // knobs a removal dropped). Unknown, removed or added ids are skipped.
    // `updatedEdgeIds` are surviving edges changed in place (an undone
    // amount, a re-pointed wire): each goes out in removedEdgeIds and again
    // in addedEdges, so the frontend replaces it.
    juce::var topologyDeltaToVar (const ProjectController& controller, const TopologySnapshot& before,
                                  const std::vector<NodeId>& updatedNodeIds = {},
                                  const std::vector<EdgeId>& updatedEdgeIds = {});

    // Every Group above `id`, innermost first; empty at the root or for an
    // unknown id. A removal that drops an exposed-param mirror can cascade
    // up this chain, so ungroup/convert pass all of them as updatedNodeIds
    // (a Group carries only mirror params, so this stays cheap).
    std::vector<NodeId> ancestorGroupIds (const ProjectController& controller, NodeId id);

    // One node edited in place (a Clips node's input added, removed or
    // renamed, a Mixer input removed, ...): { node, extraNodes, edges,
    // removedEdgeIds, canUndo, canRedo, tempo, isPlaying }. `node` is that
    // node's fresh descriptor; `extraNodes` the fresh descriptors of any
    // other node the edit also changed (a Group whose mirror knob appeared);
    // `edges` every current edge touching any of those nodes, so a wire the
    // edit re-pointed in place (same id, new port) comes back too;
    // removedEdgeIds the edges in `before` that are gone now. Lets the
    // frontend patch those nodes instead of refetching the whole graph,
    // which froze the UI on a heavy project.
    juce::var nodePatchToVar (const ProjectController& controller, NodeId id, const TopologySnapshot& before,
                              const std::vector<NodeId>& extraNodeIds = {});
}

} // namespace loom
