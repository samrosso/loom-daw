#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Graph topology and kind-agnostic edits, undo/redo included.
    Also the state pulls the store refreshes from. */
class GraphBridge final : public BridgeModule
{
public:
    explicit GraphBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Each returns the JS Promise value.
    // Argument shapes are documented in ui/src/bridge.ts.
    juce::var handleAddNode (const juce::Array<juce::var>& args);
    juce::var handleRemoveNode (const juce::Array<juce::var>& args);
    juce::var handleRemoveNodes (const juce::Array<juce::var>& args);
    juce::var handleDissolveNode (const juce::Array<juce::var>& args);
    juce::var handleRenameNode (const juce::Array<juce::var>& args);

    // The node's background accent colour.
    juce::var handleSetNodeColor (const juce::Array<juce::var>& args);
    juce::var handleConnectEdge (const juce::Array<juce::var>& args);
    juce::var handleDisconnectEdge (const juce::Array<juce::var>& args);
    juce::var handleSetParam (const juce::Array<juce::var>& args);

    // Live audio only, called on every knob drag tick.
    // handleSetParam commits on release, with undo.
    juce::var handlePreviewParam (const juce::Array<juce::var>& args);
    juce::var handleMoveNode (const juce::Array<juce::var>& args);

    // One undo step. Args: `(moves: [{ nodeId, x, y }])`.
    juce::var handleMoveNodes (const juce::Array<juce::var>& args);

    // `(nodeId, edgeId, inPort, outPort, moves, joinNodeAdd)`
    // Returns { firstEdgeId, secondEdgeId }, or undefined if refused.
    juce::var handleSpliceNodeOntoEdge (const juce::Array<juce::var>& args);

    // Overview panel: `(nodeId, inOverview)` and `(nodeId, x, y)`.
    juce::var handleSetNodeInOverview (const juce::Array<juce::var>& args);

    // `(nodeId, audioThreadOnly)`, plugin nodes only.
    juce::var handleSetNodeAudioThreadOnly (const juce::Array<juce::var>& args);
    juce::var handleSetOverviewNodePosition (const juce::Array<juce::var>& args);

    // One undo step. Args: `(moves: [{ nodeId, x, y }])`.
    juce::var handleSetOverviewNodePositions (const juce::Array<juce::var>& args);

    // See ProjectController::duplicateNode.
    juce::var handleDuplicateNode (const juce::Array<juce::var>& args);
    juce::var handleDuplicateNodes (const juce::Array<juce::var>& args);

    // --- Node grouping: see ProjectController ---
    juce::var handleCreateGroup (const juce::Array<juce::var>& args);

    // Empty group from the Palette. Same reply as handleCreateGroup.
    juce::var handleCreateEmptyGroup (const juce::Array<juce::var>& args);
    juce::var handleUngroupNode (const juce::Array<juce::var>& args);
    juce::var handleRenameGroup (const juce::Array<juce::var>& args);
    juce::var handleAddGroupPort (const juce::Array<juce::var>& args);
    juce::var handleRemoveGroupPort (const juce::Array<juce::var>& args);
    juce::var handleRenameGroupPort (const juce::Array<juce::var>& args);
    juce::var handleSetGroupParamExposed (const juce::Array<juce::var>& args);

    juce::var handleUndo();
    juce::var handleRedo();
    juce::var undoRedoReply (const GraphTopologySnapshot& before) const;
    juce::var handleGetGraphState() const;

    // Sync scalars only, no graph walk.
    juce::var handleGetSyncState() const;

    // One new edge plus sync scalars.
    juce::var handleGetEdgeState (const juce::Array<juce::var>& args) const;

    // One node's NodePatch, no other node walked.
    juce::var handleGetNodePatch (const juce::Array<juce::var>& args) const;
    juce::var handleGetNodePorts (const juce::Array<juce::var>& args) const;
    juce::var handleDumpProjectXml() const;
    juce::var handleLogMessage (const juce::Array<juce::var>& args);

    juce::var handleSetControlTarget (const juce::Array<juce::var>& args);
    juce::var handleSetEdgeAmount (const juce::Array<juce::var>& args);
    juce::var handlePreviewEdgeAmount (const juce::Array<juce::var>& args);
    juce::var handleSetEdgeUnipolar (const juce::Array<juce::var>& args);

    JUCE_DECLARE_NON_COPYABLE (GraphBridge)
};

} // namespace loom
