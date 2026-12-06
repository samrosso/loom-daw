#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace loom
{

class ProjectController;

// Graph to JSON for the bridge. Separate so it's
// unit-testable; MainComponent can't be built headlessly.
namespace graphwire
{
    // `crashed` is passed in, keeping this testable.
    // Plugin params are sent only if `keep` says so.
    juce::var nodeDescriptorToVar (const NodeDescriptor& d, bool crashed,
                                   const std::function<bool (uint32_t)>& keep = {});

    // Keeps plugin params that have an automation lane.
    juce::var nodeDescriptorToVar (const ProjectController& controller, const NodeDescriptor& d);

    juce::var edgeToVar (const Edge& e);

    // The frontend's NodeKind union string.
    juce::String nodeKindName (NodeKind kind);

    // "audio", "midi" or "control".
    juce::String portKindToString (PortKind kind);

    // The full getGraphState() payload.
    juce::var graphStateToVar (const ProjectController& controller);

    // Taken before a mutation, for topologyDeltaToVar().
    // Never includes params; that walk is expensive.
    struct TopologySnapshot
    {
        std::unordered_map<NodeId, NodeId> nodeParents;
        std::unordered_set<EdgeId> edgeIds;
    };

    TopologySnapshot snapshotTopology (const ProjectController& controller);

    // Diffs the graph against `before` into delta JSON.
    // Full descriptors only for new nodes and edges.
    // updatedNodeIds resend descriptors of nodes edited in place.
    // updatedEdgeIds go out as removed plus added.
    // Unknown, removed or added ids are skipped.
    juce::var topologyDeltaToVar (const ProjectController& controller, const TopologySnapshot& before,
                                  const std::vector<NodeId>& updatedNodeIds = {},
                                  const std::vector<EdgeId>& updatedEdgeIds = {});

    // Every Group above `id`, innermost first.
    // Removed mirrors can cascade up this chain.
    std::vector<NodeId> ancestorGroupIds (const ProjectController& controller, NodeId id);

    // Patch for one node edited in place.
    // Includes other changed nodes and their edges.
    // Avoids full refetches, which freeze heavy projects.
    juce::var nodePatchToVar (const ProjectController& controller, NodeId id, const TopologySnapshot& before,
                              const std::vector<NodeId>& extraNodeIds = {});

    // For addNewPortId(), taken before a port-adding edit.
    std::vector<PortId> portIdsOf (const ProjectController& controller, NodeId id);

    // Sets patch.newPortId: the lowest port not in `before`.
    // Top level, so brief Control API results keep it.
    void addNewPortId (juce::var& patch, const ProjectController& controller, NodeId id,
                       const std::vector<PortId>& before);
}

} // namespace loom
