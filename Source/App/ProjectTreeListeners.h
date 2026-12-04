#pragma once

// ValueTree listeners private to ProjectController.

#include "../Graph/GraphTypes.h"

#include <juce_data_structures/juce_data_structures.h>

#include <unordered_set>
#include <utility>
#include <vector>

namespace loom
{

// Any tree change sets `dirty`, for autosave.
struct DirtyTracker final : public juce::ValueTree::Listener
{
    bool dirty = false;
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { dirty = true; }
    void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { dirty = true; }
    void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { dirty = true; }
    void valueTreeChildOrderChanged (juce::ValueTree&, int, int) override { dirty = true; }
};

// Records which top-level Nodes tree mutations touched.
//
// undo()/redo() attach a local one around a single call.
// saveTouchedTracker stays attached, for autosave.
// Byte-comparing pluginState failed: it's usually stale.
struct TouchedNodeTracker final : public juce::ValueTree::Listener
{
    std::unordered_set<NodeId> touchedNodeIds;

    static juce::ValueTree findOwningNode (juce::ValueTree vt)
    {
        while (vt.isValid() && vt.getType() != juce::Identifier ("Node"))
            vt = vt.getParent();
        return vt;
    }

    void recordIfNode (juce::ValueTree vt)
    {
        const auto node = findOwningNode (vt);
        if (node.isValid())
            touchedNodeIds.insert (static_cast<NodeId> (static_cast<int64_t> (node.getProperty ("id"))));
    }

    // True while only param values and x/y changed.
    // Only recorded when constructed with true.
    bool onlyParamValuesAndPositions = true;
    std::vector<std::pair<NodeId, uint32_t>> changedParams;
    std::unordered_set<NodeId> movedNodeIds;

    // True while only top-level Nodes/Edges
    // were added or removed. x/y moves allowed.
    bool onlyTopLevelNodesAndEdges = true;
    std::vector<NodeId> addedNodeIds, removedNodeIds;
    std::vector<EdgeId> addedEdgeIds, removedEdgeIds;

    // True while changes stay inside the Arrangement child.
    // Such steps need no graph rebuild.
    bool onlyArrangement = true;
    bool sawArrangement = false;

    // For tryApplyNodeUndoDelta(): only changes inside
    // existing nodes, edge props, tempo or Arrangement.
    // The ids are edges with changed properties.
    bool onlyNodeInternalsAndEdgeProps = true;
    std::unordered_set<EdgeId> changedEdgeIds;
    bool tempoChanged = false;

    static bool isInArrangement (juce::ValueTree vt)
    {
        for (; vt.isValid(); vt = vt.getParent())
            if (vt.getType() == juce::Identifier ("Arrangement"))
                return true;
        return false;
    }

    // Step details recorded only when true.
    // So the permanent tracker doesn't grow.
    explicit TouchedNodeTracker (bool recordStepDetailsIn = false) : recordStepDetails (recordStepDetailsIn) {}

    void valueTreePropertyChanged (juce::ValueTree& vt, const juce::Identifier& property) override
    {
        recordIfNode (vt);
        if (! recordStepDetails)
            return;

        if (isInArrangement (vt))
        {
            sawArrangement = true;
            onlyParamValuesAndPositions = false;
            onlyTopLevelNodesAndEdges = false;
            return;
        }
        onlyArrangement = false;

        const auto parent = vt.getParent();

        if (vt.getType() == juce::Identifier ("Edge") && parent.isValid() && ! parent.getParent().isValid())
            changedEdgeIds.insert (static_cast<EdgeId> (static_cast<int64_t> (vt.getProperty ("edgeId"))));
        else if (! parent.isValid() && property == juce::Identifier ("tempo"))
            tempoChanged = true;
        else if (! findOwningNode (vt).isValid())
            onlyNodeInternalsAndEdgeProps = false;

        if (vt.getType() == juce::Identifier ("Param") && property == juce::Identifier ("paramDefault")
            && parent.isValid() && parent.getType() == juce::Identifier ("Node"))
        {
            onlyTopLevelNodesAndEdges = false;
            changedParams.emplace_back (static_cast<NodeId> (static_cast<int64_t> (parent.getProperty ("id"))),
                                        static_cast<uint32_t> (static_cast<int> (vt.getProperty ("paramId"))));
        }
        else if (vt.getType() == juce::Identifier ("Node")
                 && (property == juce::Identifier ("x") || property == juce::Identifier ("y")))
        {
            movedNodeIds.insert (static_cast<NodeId> (static_cast<int64_t> (vt.getProperty ("id"))));
        }
        else
        {
            onlyParamValuesAndPositions = false;
            onlyTopLevelNodesAndEdges = false;
        }
    }
    void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child) override
    {
        recordIfNode (parent);
        recordIfNode (child);
        if (recordStepDetails)
        {
            onlyParamValuesAndPositions = false;
            recordTopLevelChild (parent, child, addedNodeIds, addedEdgeIds);
        }
    }
    void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int) override
    {
        recordIfNode (parent);
        recordIfNode (child);
        if (recordStepDetails)
        {
            onlyParamValuesAndPositions = false;
            recordTopLevelChild (parent, child, removedNodeIds, removedEdgeIds);
        }
    }
    void valueTreeChildOrderChanged (juce::ValueTree&, int, int) override
    {
        if (recordStepDetails)
        {
            onlyParamValuesAndPositions = false;
            onlyTopLevelNodesAndEdges = false;
            onlyArrangement = false;
            onlyNodeInternalsAndEdgeProps = false;
        }
    }

private:
    bool recordStepDetails = false;

    void recordTopLevelChild (const juce::ValueTree& parent, const juce::ValueTree& child,
                              std::vector<NodeId>& nodeIds, std::vector<EdgeId>& edgeIds)
    {
        // Arrangement replaces don't disqualify the delta path.
        if (isInArrangement (child) || isInArrangement (parent))
        {
            sawArrangement = true;
            return;
        }
        onlyArrangement = false;

        // Changes inside a Node are its own state.
        // So is a same-id replaceNode, checked later.
        const bool rootNode = ! parent.getParent().isValid() && child.getType() == juce::Identifier ("Node");
        if (! rootNode && ! findOwningNode (parent).isValid())
            onlyNodeInternalsAndEdgeProps = false;

        if (! parent.getParent().isValid() && child.getType() == juce::Identifier ("Node"))
            nodeIds.push_back (static_cast<NodeId> (static_cast<int64_t> (child.getProperty ("id"))));
        else if (! parent.getParent().isValid() && child.getType() == juce::Identifier ("Edge"))
            edgeIds.push_back (static_cast<EdgeId> (static_cast<int64_t> (child.getProperty ("edgeId"))));
        else
            onlyTopLevelNodesAndEdges = false;
    }
};

} // namespace loom
