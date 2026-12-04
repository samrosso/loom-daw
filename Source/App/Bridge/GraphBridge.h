#pragma once

#include "BridgeModule.h"

namespace loom
{

/*  Graph topology and parameter edits that apply to any node kind: add,
    remove, rename, colour, connect, move, splice, duplicate, grouping,
    modulation edges, undo/redo, and the state pulls the store refreshes
    from (getGraphState, getSyncState, getEdgeState, getNodePatch). */
class GraphBridge final : public BridgeModule
{
public:
    explicit GraphBridge (BridgeContext& context) : BridgeModule (context) {}

    void registerFunctions (NativeFunctionRegistrar&) override;

private:
    // Each returns the juce::var to complete the JS Promise with. Argument
    // shapes are documented in ui/src/bridge.ts, which is the single other
    // place that needs to agree with these.
    juce::var handleAddNode (const juce::Array<juce::var>& args);
    juce::var handleRemoveNode (const juce::Array<juce::var>& args);
    juce::var handleDissolveNode (const juce::Array<juce::var>& args);
    juce::var handleRenameNode (const juce::Array<juce::var>& args);

    // Any node kind's own background accent color — see ProjectController::
    // setNodeColor for the false-return contract.
    juce::var handleSetNodeColor (const juce::Array<juce::var>& args);
    juce::var handleConnectEdge (const juce::Array<juce::var>& args);
    juce::var handleDisconnectEdge (const juce::Array<juce::var>& args);
    juce::var handleSetParam (const juce::Array<juce::var>& args);

    // M10 polish: the live-audio-only half of setParam — see
    // ProjectController::previewParam's doc comment. Called on every
    // pointer-move tick of a knob drag; handleSetParam is still what runs on
    // release for the undo-tracked commit.
    juce::var handlePreviewParam (const juce::Array<juce::var>& args);
    juce::var handleMoveNode (const juce::Array<juce::var>& args);

    // One undo step. Args: (moves: [{ nodeId, x, y }]).
    juce::var handleMoveNodes (const juce::Array<juce::var>& args);

    // See ProjectController::spliceNodeOntoEdge. Args: (nodeId, edgeId,
    // inPort, outPort, moves: [{ nodeId, x, y }], joinNodeAdd).
    // Returns { firstEdgeId, secondEdgeId }, or undefined if refused.
    juce::var handleSpliceNodeOntoEdge (const juce::Array<juce::var>& args);

    // Overview panel — see ProjectController::setNodeInOverview/
    // setOverviewNodePosition's own doc comments. Args: (nodeId,
    // inOverview) / (nodeId, x, y).
    juce::var handleSetNodeInOverview (const juce::Array<juce::var>& args);

    // Parallel graph render: (nodeId, audioThreadOnly), plugin nodes only.
    juce::var handleSetNodeAudioThreadOnly (const juce::Array<juce::var>& args);
    juce::var handleSetOverviewNodePosition (const juce::Array<juce::var>& args);

    // One undo step. Args: (moves: [{ nodeId, x, y }]).
    juce::var handleSetOverviewNodePositions (const juce::Array<juce::var>& args);

    // Classic node-editor "duplicate" - see ProjectController::duplicateNode's
    // doc comment. Sources sampleRate/blockSize from the current device the
    // same way handleUndo/handleRedo do.
    juce::var handleDuplicateNode (const juce::Array<juce::var>& args);
    juce::var handleDuplicateNodes (const juce::Array<juce::var>& args);

    // --- Node grouping — see ProjectController::createGroup/ungroupNode/
    // renameGroup/addGroupPort/removeGroupPort/renameGroupPort's own doc
    // comments for what each does. ---
    juce::var handleCreateGroup (const juce::Array<juce::var>& args);

    // The Palette's new "Group" entry, dragged as an empty (no members) row
    // rather than a preset — see ProjectController::createEmptyGroup. Same
    // GraphDelta-plus-groupId shape handleCreateGroup returns just above
    // (graphDeltaToVar's own generic node/edge diff covers any count, so
    // this fixed 3-node case needs no bespoke patch-building of its own).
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

    // Lightweight counterpart to handleGetGraphState() — canUndo/canRedo/
    // tempo/isPlaying only, no nodes/edges walk. See store.ts's syncState()
    // for which edits use this instead of a full refresh().
    juce::var handleGetSyncState() const;

    // Same rationale as handleGetSyncState() above, for the one case that
    // still needs a topology update: a fresh connectEdge(). Returns just
    // that one edge (edgeToVar, no node/param walk) plus the same sync
    // scalars — see store.ts's onConnect() for which call this replaced.
    juce::var handleGetEdgeState (const juce::Array<juce::var>& args) const;

    // One node's NodePatch, no other node walked. See store.ts's
    // Resampler stale-descriptor check, the call that replaced a refresh().
    juce::var handleGetNodePatch (const juce::Array<juce::var>& args) const;
    juce::var handleDumpProjectXml() const;
    juce::var handleLogMessage (const juce::Array<juce::var>& args);

    juce::var handleSetControlTarget (const juce::Array<juce::var>& args);
    juce::var handleSetEdgeAmount (const juce::Array<juce::var>& args);
    juce::var handlePreviewEdgeAmount (const juce::Array<juce::var>& args);
    juce::var handleSetEdgeUnipolar (const juce::Array<juce::var>& args);

    JUCE_DECLARE_NON_COPYABLE (GraphBridge)
};

} // namespace loom
