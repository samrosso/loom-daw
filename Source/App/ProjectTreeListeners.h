#pragma once

// juce::ValueTree::Listeners ProjectController attaches to its project tree,
// moved out of ProjectController.h. Private to ProjectController.

#include "../Graph/GraphTypes.h"

#include <juce_data_structures/juce_data_structures.h>

#include <unordered_set>
#include <utility>
#include <vector>

namespace loom
{

// Autosave/isDirty support: a plain juce::ValueTree::Listener (rather
// than a ChangeListener on projectState's private UndoManager, which
// ProjectController has no accessor for) attached to
// projectState.getTree() in ProjectController's constructor. Every
// override just sets `dirty = true`; none needs to inspect what changed,
// only that something did, since isDirty()'s only consumer (the autosave
// timer) treats any change the same way.
// ProjectController::saveProjectToFile()/loadProjectFromFile() clear it.
struct DirtyTracker final : public juce::ValueTree::Listener
{
    bool dirty = false;
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override { dirty = true; }
    void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override { dirty = true; }
    void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override { dirty = true; }
    void valueTreeChildOrderChanged (juce::ValueTree&, int, int) override { dirty = true; }
};

// "Which nodes has the tree actually touched" signal, same
// DirtyTracker-shaped juce::ValueTree::Listener precedent as above. Used
// two ways by two ProjectController owners, sharing this type since both
// just need "which node id(s) did a span of tree mutations touch":
// undo()/redo()
// construct their own local instance, scoped ON (attached/detached
// around) a single projectState.undo()/redo() call rather than
// permanently attached. See undo()/redo()'s .cpp comment for why a
// byte-comparison against NodeDescriptor::pluginState (the first attempt)
// was unreliable: pluginState is only populated at an explicit save, so
// it's stale/empty for most of a session regardless of whether a node
// changed. juce::UndoManager replays every property/child change
// synchronously within undo()/redo(), so every callback here fires
// bracketed by attach/detach with nothing missed. saveTouchedTracker
// (a ProjectController member) is the other owner, a single instance
// permanently attached for the life of its ProjectController, backing
// autosaveToFile()'s
// incremental plugin-state capture. Either way, walks each changed tree
// up to its owning top-level "Node" child and records that node's id;
// the particular property/child that changed doesn't matter.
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

    // undo()/redo()'s fast-path signal: stays true only while every
    // change seen is a Param's value property (paramDefault) or a
    // Node's canvas x/y. Any child add/remove/reorder, or any other
    // property, clears it. Only recorded when constructed with true.
    bool onlyParamValuesAndPositions = true;
    std::vector<std::pair<NodeId, uint32_t>> changedParams;
    std::unordered_set<NodeId> movedNodeIds;

    // undoOrRedo()'s second fast-path signal: stays true only while every
    // change seen is a top-level Node/Edge child added or removed (no
    // property edit but a Node's canvas x/y, no reorder, no nested
    // child, no other root child). The ids are what that step
    // added/removed.
    bool onlyTopLevelNodesAndEdges = true;
    std::vector<NodeId> addedNodeIds, removedNodeIds;
    std::vector<EdgeId> addedEdgeIds, removedEdgeIds;

    // Arrangement panel: the third fast-path signal. True only while
    // every change seen is inside the root-level Arrangement child (an
    // arrangement edit's wholesale replace is one root child removal
    // plus one add). Such a step needs no graph rebuild at all, just
    // ProjectController::rebuildArrangementFromProjectState().
    bool onlyArrangement = true;
    bool sawArrangement = false;

    // The fourth signal, for tryApplyNodeUndoDelta(): stays true only
    // while every change seen is inside an existing top-level Node, a
    // root Node replaced under its own id, a property of a top-level
    // Edge, the root's tempo, or the Arrangement child. No Edge is added
    // or removed. The edge ids are the Edges whose properties changed.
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

    // The step-detail fields above are only recorded when true, so the
    // permanently attached saveTouchedTracker does not grow them forever.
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
        // A root-level Arrangement replace rides along with a node
        // add/remove (deleting a switch prunes its lane in the same
        // step) without disqualifying the delta path: the arrangement
        // is rebuilt separately after every undo/redo.
        if (isInArrangement (child) || isInArrangement (parent))
        {
            sawArrangement = true;
            return;
        }
        onlyArrangement = false;

        // A child added to or removed from inside a Node is that node's
        // own state. So is a root Node removed and re-added under the
        // same id (ProjectState::replaceNode, a sample load); undoOrRedo
        // checks that pairing on addedNodeIds/removedNodeIds. Anything
        // else at the root is not.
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
