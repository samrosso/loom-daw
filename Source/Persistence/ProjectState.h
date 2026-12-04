#pragma once

#include "../Graph/GraphModel.h"

#include <juce_data_structures/juce_data_structures.h>

#include <optional>

namespace loom
{

/**
    ValueTree-backed project state, undo/redo, and (from M8) serialisation —
    §3.1. The same tree that backs undo/redo is what gets written to disk, so
    there is one representation instead of two.

    DESIGN NOTE: ProjectState and GraphModel are deliberately independent in
    M1 — neither references the other. ProjectState's mutators (addNode,
    connect, ...) mirror an already-validated change into the tree; they do
    not themselves validate port compatibility or generate edge ids — that is
    GraphModel's job. The expected calling convention (exercised by the M2
    native-function bridge, not yet written) is:

        const EdgeId id = graphModel.connect (from, fromPort, to, toPort);
        if (id != invalidEdgeId)
            projectState.connect (id, from, fromPort, to, toPort);

    loadInto() / saveFrom() are the explicit sync points between the two.
    M1 has no long-lived caller that needs them kept continuously in sync (no
    MainComponent/native bridge exists yet), so this class does not decide how
    that should be automated. A tree listener that rebuilds GraphModel on
    every property change would be actively wrong once M3's live
    AudioProcessorGraph exists — §2.3 requires batching rapid edits, not a
    rebuild per keystroke — and that batching strategy needs an actual audio
    graph to be designed against. That decision belongs to M2/M3.
*/
class ProjectState
{
public:
    ProjectState();
    ~ProjectState();

    // --- Mutators: mirror an already-decided change into the tree ---
    void addNode (const NodeDescriptor& d);

    // §8, M10 polish: replaces an *existing* node's full descriptor in
    // place — for ProjectController::instantiatePlugin(), which fills in a
    // node that was already added empty (see NodeKind::PluginInstance's
    // "spawns empty, picked later" flow). One undo step, same as every
    // other mutator here; deliberately not implemented as removeNode() +
    // addNode() in sequence — each already opens its own transaction, which
    // would make this cost two undo steps instead of one. A no-op if `d.id`
    // isn't already present. joinNodeAdd: see beginUndoStepOrJoinNodeAdd().
    void replaceNode (const NodeDescriptor& d, bool joinNodeAdd = false);

    void removeNode (NodeId id);          // also removes edges referencing it

    // Node grouping: removeNode()'s counterpart without its own
    // transaction — same "caller controls the transaction boundary"
    // contract as appendNode() below. ProjectController::removeNode()'s
    // Group case removes the group's own Group Input/Output children
    // alongside the group itself as one undo step; only one of those
    // several removals should open the transaction.
    void removeNodeNoTransaction (NodeId id);

    // Node grouping: addNode()'s counterpart without its own transaction —
    // same "caller controls the transaction boundary" contract as
    // removeNodeNoTransaction/setNodePortsNoTransaction below.
    // ProjectController::createGroup() must add three new nodes (the Group
    // shell plus its auto-created Group Input/Group Output children) as a
    // single undo step; the caller opens the transaction with one addNode()
    // call, then uses this for the other two.
    void appendNode (const NodeDescriptor& d);

    // `amount`/`unipolar` mirror a Control edge's persisted modulation depth/
    // polarity (see GraphModel::restoreEdge's identical trailing parameters)
    // — 0.0/false for every other edge kind, which are also connect()'s own
    // defaults so every pre-modulation-system call site keeps compiling
    // unchanged.
    void connect (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount = 0.0f,
                  bool unipolar = false);
    void disconnect (EdgeId edgeId);

    // Node grouping: connect()/disconnect()'s counterparts without their
    // own transaction — same "caller controls the transaction boundary"
    // contract as appendNode()/setNodeParentGroup() above.
    // ProjectController::createGroup() must replace each edge that already
    // crossed the new group's boundary with two new edges (external <->
    // Group, GroupInput/Output <-> member) as part of the SAME single undo
    // step that creates the group itself, not three extra ones.
    void connectNoTransaction (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort,
                                float amount = 0.0f, bool unipolar = false);
    void disconnectNoTransaction (EdgeId edgeId);
    void setParam (NodeId nodeId, uint32_t paramId, float value);
    void setParamExposed (NodeId nodeId, uint32_t paramId, bool exposed);   // M5, §6.2

    // Node grouping: setParam()'s counterpart for the "other side" of a
    // Group-mirrored knob write (see GraphModel::setParam's two-way sync
    // comment) — same body as setParam() but no beginNewTransaction(), so
    // it folds into whichever transaction the caller's own setParam() call
    // for the primary side already opened. A no-op if `nodeId` isn't
    // present.
    void setParamNoTransaction (NodeId nodeId, uint32_t paramId, float value);

    // Modulation system: mirrors GraphModel::setEdgeAmount — a no-op if
    // `edgeId` isn't present.
    void setEdgeAmount (EdgeId edgeId, float amount);

    // Modulation system: mirrors GraphModel::setEdgeUnipolar — a no-op if
    // `edgeId` isn't present.
    void setEdgeUnipolar (EdgeId edgeId, bool unipolar);

    // Modulation system: mirrors GraphModel::setControlTarget's enable path
    // as a single undo step — appends one Control input Port child and
    // sets the target param's mappedControlPort property (the param itself
    // already exists; only this cross-reference is new). Mirrors
    // appendPortAndParam's shape, minus the new-param half. A no-op if
    // `nodeId` isn't present.
    void addControlPort (NodeId nodeId, const PortDescriptor& port, uint32_t paramId);

    // Counterpart for the disable path — removes the Port child with the
    // given id and clears the target param's mappedControlPort property, as
    // one undo step. Any edge that was wired into the removed port must be
    // mirror-disconnected by the caller *before* this is called (see
    // ProjectController::setControlTarget) — GraphModel::setControlTarget's
    // own disable path drops those edges internally but has no route back
    // into ProjectState (§3.1: GraphModel is deliberately independent of
    // it). A no-op if `nodeId` isn't present.
    void removeControlPort (NodeId nodeId, PortId portId, uint32_t paramId);

    // Same as removeControlPort, folded into whatever transaction is open
    // (a cascading Group un-expose, ProjectController::unexposeGroupParam).
    void removeControlPortNoTransaction (NodeId nodeId, PortId portId, uint32_t paramId);

    // Node grouping: mirrors GraphModel::setGroupParamExposed's enable path
    // — appends `mirrorParam` (already carrying groupExposedFromNode/Param)
    // as a new Param child on `groupNodeId`'s tree entry, and sets
    // `paramExposedToGroup` on the source param's own Param child
    // (`sourceNodeId`/`sourceParamId`). One undo step. A no-op if either
    // node isn't present. Only ever called for the direct user-facing
    // "expose" gesture — unlike the disable path below, enabling is never a
    // cascading side effect of some other mutation, so there's no
    // NoTransaction counterpart.
    void addGroupExposedParam (NodeId groupNodeId, const ParamDescriptor& mirrorParam,
                               NodeId sourceNodeId, uint32_t sourceParamId);

    // Counterpart for the disable path — removes the mirror Param child
    // (`mirrorParamId`) from `groupNodeId` and clears `paramExposedToGroup`
    // on the source param's own Param child, as one undo step. A no-op if
    // either node isn't present.
    void removeGroupExposedParam (NodeId groupNodeId, uint32_t mirrorParamId,
                                  NodeId sourceNodeId, uint32_t sourceParamId);

    // removeGroupExposedParam()'s counterpart without its own transaction —
    // same "caller controls the transaction boundary" contract as
    // appendNode()/setNodeParentGroup() above. ProjectController::
    // removeNode() must drop a deleted member's exposed-param mirror(s) (or
    // a deleted Group's promoted members' now-dangling flags) as part of
    // the SAME single undo step that removes the node/group itself, not an
    // extra one per exposed param.
    void removeGroupExposedParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId,
                                               NodeId sourceNodeId, uint32_t sourceParamId);

    // Re-points a Group mirror at its source's new param id, for a source
    // whose params were renumbered (ProjectController::removeMacroKnob).
    // No transaction of its own. A no-op if the mirror isn't present.
    void setGroupMirrorSourceParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId, uint32_t sourceParamId);

    // Renames one Param child, for a Group mirror following its renamed
    // Macro knob. No transaction of its own. A no-op if absent.
    void setParamNameNoTransaction (NodeId nodeId, uint32_t paramId, const juce::String& name);

    void setNodePosition (NodeId nodeId, juce::Point<float> position);

    // setNodePosition()'s counterpart without its own transaction, for a
    // gesture that moves nodes and rewires them as one undo step
    // (ProjectController::spliceNodeOntoEdge).
    void setNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position);

    // Opens a transaction for a caller that only uses NoTransaction mutators
    // and may turn out to change nothing, so no mutator can open it.
    void beginUndoStep() { undoManager.beginNewTransaction(); }

    // beginUndoStep(), except that the next changes join the latest undo step
    // if that step is addNode(id). A catalogue drop adds a node, then fills it
    // in and splices it, and one Undo must take all of it back. Plugin loads
    // take seconds, so another edit can land first: the name check keeps the
    // load out of that edit's step, which then costs a step of its own.
    void beginUndoStepOrJoinNodeAdd (NodeId id);

    // Overview panel: mirrors GraphModel::setNodeInOverview — opens its own
    // transaction, same "standalone user gesture" precedent setNodePosition
    // above follows (unlike setNodeParentGroup below, which deliberately
    // folds into a caller's existing transaction). false REMOVES all three
    // Overview properties rather than writing inOverview = false — see the
    // .cpp for why. A no-op if `nodeId` isn't present.
    void setNodeInOverview (NodeId nodeId, bool inOverview);

    // Parallel graph render: mirrors GraphModel::setNodeAudioThreadOnly,
    // one undo step. Absent means off.
    void setNodeAudioThreadOnly (NodeId nodeId, bool audioThreadOnly);

    // Subgraph freeze: writes d's frozenBy and freeze* fields onto node
    // d.id, removing whichever are unset. No transaction of its own: a
    // freeze or unfreeze touches every member as one undo step, opened by
    // the caller with beginUndoStep().
    void setNodeFreezeNoTransaction (const NodeDescriptor& d);

    // Overview panel: mirrors GraphModel::setOverviewNodePosition, same
    // shape as setNodePosition above but for the Overview canvas's
    // independent ovx/ovy properties. A no-op if `nodeId` isn't present.
    void setOverviewNodePosition (NodeId nodeId, juce::Point<float> position);

    // Same "several nodes, one undo step" use as setNodePositionNoTransaction.
    void setOverviewNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position);

    // Node grouping: reparents a node (invalidNodeId = root). No
    // beginNewTransaction() — mirrors appendPortAndParam's "caller controls
    // the transaction boundary" contract, since this is meant to fold into
    // whichever transaction the caller's own removeNode()/addNode() call
    // just opened rather than costing its own undo step. A no-op if
    // `nodeId` isn't present.
    void setNodeParentGroup (NodeId nodeId, NodeId parentGroupId);

    // Node grouping: renames a Group node — its own standalone user
    // gesture, so (unlike setNodeParentGroup above) this opens its own
    // transaction, same precedent as setParam()/setNodePosition(). A no-op
    // if `nodeId` isn't present.
    void setGroupName (NodeId nodeId, juce::String name);

    // Any node kind — mirrors setGroupName above, one undo transaction per
    // pick. An empty string clears the override. A no-op if `nodeId` isn't
    // present.
    void setNodeColor (NodeId nodeId, juce::String color);

    // PianoInput: mirrors which hardware MIDI input device a Piano Input
    // node forwards, onto its Node child's two properties as one undo step —
    // the ProjectState half of ProjectController::setPianoInputDevice, same
    // "settings-ish edit, one transaction" shape as setGroupName above.
    // An empty `identifier` clears both properties (the explicit "None"
    // choice). A no-op if `nodeId` isn't present.
    void setPianoInputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName);

    // MidiOutput: the same, for a MIDI Output node's output device.
    void setMidiOutputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName);

    // M11: replaces a node's *entire* Port and Bus child list —
    // ProjectController::setPluginBusEnabled's mirror after a sidechain-bus
    // toggle re-derives the whole port list rather than one incremental
    // change (see its own comment for why), so this drops every existing
    // Port/Bus child and re-adds the given ones, unlike
    // appendPortAndParam()'s incremental growth. One undo step, same
    // transaction-per-call precedent as setParamExposed(). A no-op if
    // `nodeId` isn't present.
    void setNodePorts (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                       const std::vector<PluginBusDescriptor>& buses);

    // Macro node: replaces a node's *entire* Port and Param child lists
    // together, as one undo step. A Macro node's knobs are port/param pairs
    // that must stay in lockstep (knob N is port id N and param id N — see
    // MacroProcessor.h), so adding/removing/renaming one rewrites both;
    // doing that as setNodePorts plus a separate params call would cost two
    // undo steps for one user gesture and would leave the tree briefly
    // self-inconsistent in between. A no-op if `nodeId` isn't present.
    void setNodePortsAndParams (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                const std::vector<ParamDescriptor>& params);

    // setNodePortsAndParams()'s counterpart without its own transaction, for
    // a knob removal that also un-exposes a Group mirror in the same step.
    void setNodePortsAndParamsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                             const std::vector<ParamDescriptor>& params);

    // Button Macro node: setNodePortsAndParams's exact analogue for a node
    // whose "second list" is ButtonMacroButton entries (id + name) rather
    // than ParamDescriptors — a button's Control Out/Midi Out port pair and
    // its own ButtonMacroButton entry must stay in lockstep the same way a
    // Macro knob's port/param pair does (see ButtonMacroButtonProcessor::
    // controlOutPortId/midiOutPortId), so adding/removing/renaming one
    // rewrites both lists atomically, one undo step. A no-op if `nodeId`
    // isn't present.
    void setNodePortsAndButtonMacroButtons (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                            const std::vector<ButtonMacroButton>& buttons);

    // Node grouping: setNodePorts()'s counterpart without its own
    // transaction — same "caller controls the transaction boundary"
    // contract as appendNode() above. ProjectController::addGroupPort/
    // removeGroupPort/renameGroupPort must update TWO nodes' port lists (a
    // Group Input/Output node's own, and its parent Group's mirrored copy)
    // as one undo step. A no-op if `nodeId` isn't present.
    void setNodePortsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                    const std::vector<PluginBusDescriptor>& buses);

    // M8, §7: writes a plugin's captured getStateInformation() blob directly
    // onto its node — deliberately NOT run through undoManager (nullptr),
    // unlike every mutator above. This only ever runs right before a project
    // save (see ProjectController::saveProjectToFile), as a snapshot of
    // whatever the live plugin's state already is; it isn't a user edit, and
    // undo/redo travelling backward through a sequence of raw state blobs
    // would be meaningless (undo already restores plugin state a different
    // way — see ProjectController's plugin-reload path). Silently ignores an
    // unknown node, same contract as setParam().
    void setPluginState (NodeId nodeId, const juce::MemoryBlock& state);

    // M10: a PianoRoll or Sequencer node's full pattern — same "silently
    // ignore an unknown node" contract as setParam() (kind itself isn't
    // checked here; ProjectController's own callers — setPianoRollNotes,
    // setSequencerSteps — already validate kind before reaching this).
    // Undoable, matching setParam()'s own transaction-per-call precedent (a
    // pattern edit is a user action, unlike setPluginState()'s save-time
    // snapshot above).
    void setMidiNotes (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats);

    // Piano Roll v2: replaces the node's <PianoRollLane> children. Joins the
    // caller's open undo step (ProjectController::setPianoRollLanes opens it).
    void setPianoRollLanesNoTransaction (NodeId nodeId, const std::vector<PianoRollLane>& lanes);

    // setMidiNotes()'s counterpart without its own transaction — same
    // "caller controls the transaction boundary" contract as
    // setParamNoTransaction/connectNoTransaction above. ProjectController::
    // setSequencerRate needs its Rate param change and its rescaled-pattern
    // rewrite to land as the SAME single undo step, not two, since undoing
    // only one half would leave the pattern and the Rate control
    // disagreeing.
    void setMidiNotesNoTransaction (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats);

    // MidiSwitch: replaces a switcher's Rotation steps and Random weights
    // wholesale — mode/grid-division ride as ordinary Param children (see
    // ProjectController::buildDescriptor's NodeKind::MidiSwitch case), so
    // this only owns the structured per-input fields a Param can't
    // represent. The mode/gridNumerator/gridDenominator parameters are
    // accepted for call-site symmetry with GraphModel::setMidiSwitchState
    // but currently unused here — kept as named parameters (not renamed to
    // `MidiSwitchMode, int, int`) so a future persisted-grid-as-fraction
    // need doesn't have to touch every call site's argument list again.
    // Silently ignores an unknown node, same contract as setMidiNotes.
    void setMidiSwitchState (NodeId nodeId, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             const std::vector<MidiSwitchRotationStep>& rotation,
                             const std::vector<MidiSwitchInputWeight>& weights);

    // A CurveLfo node's full drawn waveform — same "silently ignore an
    // unknown node, kind checked by the caller" contract as setMidiNotes
    // above (ProjectController::setCurveLfoPoints already validates kind).
    // Undoable, same transaction-per-call precedent as setMidiNotes.
    void setCurveLfoPoints (NodeId nodeId, const std::vector<CurveLfoPoint>& points);

    // An Oscillator node's Waveform::Custom drawn shape — same contract and
    // transaction-per-call precedent as setCurveLfoPoints just above
    // (ProjectController::setOscillatorWaveform already validates kind and
    // sorts/clamps the points).
    void setOscillatorWaveform (NodeId nodeId, const std::vector<CurveLfoPoint>& points);

    // Explicit +/- input buttons pass: setMidiSwitchState's counterpart
    // without its own transaction — same "caller controls the transaction
    // boundary" contract as setNodePortsNoTransaction. ProjectController::
    // removeMidiSwitchInput must update a node's Port list AND its pruned
    // Rotation/Weights together as one undo step (removing an input can
    // orphan Rotation steps/weights that referenced it); this lets it fold
    // into the same transaction its own setNodePorts() call already opened,
    // the same "open once, fold NoTransaction siblings into it" shape
    // ProjectController::removeMacroKnob already uses for setNodePortsAndParams
    // plus disconnectNoTransaction. A no-op if `nodeId` isn't present.
    void setMidiSwitchStateNoTransaction (NodeId nodeId, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                                          const std::vector<MidiSwitchRotationStep>& rotation,
                                          const std::vector<MidiSwitchInputWeight>& weights);

    // AudioSwitch: setMidiSwitchState's exact analogue — same "mode/grid
    // ride as ordinary Param children, this only owns Rotation/Weights"
    // contract. Silently ignores an unknown node.
    void setAudioSwitchState (NodeId nodeId, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              const std::vector<AudioSwitchRotationStep>& rotation,
                              const std::vector<AudioSwitchInputWeight>& weights);

    // AudioSwitch: setMidiSwitchStateNoTransaction's exact analogue — same
    // "caller controls the transaction boundary" contract.
    void setAudioSwitchStateNoTransaction (NodeId nodeId, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                                           const std::vector<AudioSwitchRotationStep>& rotation,
                                           const std::vector<AudioSwitchInputWeight>& weights);

    // AudioLoop: a node's full track/clip arrangement, replaced wholesale —
    // same "no meaningful diff, just replace" contract as setMidiNotes,
    // generalized one level deeper (tracks of clips). Used for every
    // add/remove/move/trim/delete/length-change edit alike, mirroring
    // PianoRollNode.tsx's own precedent of always resending the whole notes
    // array on any single edit. Undoable, transaction-per-call, same
    // precedent as setMidiNotes. A no-op if `nodeId` isn't present.
    void setAudioLoopTracks (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats);

    // setAudioLoopTracks()'s counterpart without its own transaction — same
    // "caller controls the transaction boundary" contract as
    // setNodePortsNoTransaction/setMidiSwitchStateNoTransaction above.
    // ProjectController::addAudioLoopTrack/removeAudioLoopTrack must update
    // a node's Port list (via setNodePortsAndParams) AND its track/clip
    // array together as one undo step. A no-op if `nodeId` isn't present.
    void setAudioLoopTracksNoTransaction (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks,
                                          double loopLengthBeats);

    // Resampler node design: a node's full section list plus which one is
    // selected, replaced wholesale — same "no meaningful diff, just
    // replace" contract as setAudioLoopTracks above. Called by
    // ProjectController on every commit-worthy change (a capture
    // finalizing, a rename, a delete, a selection change) — never on a
    // live-preview tick. Undoable, transaction-per-call. A no-op if
    // `nodeId` isn't present.
    void setResamplerSections (NodeId nodeId, const std::vector<ResamplerSection>& sections, int selectedSection);

    // Tunnel In/Out: mirrors GraphModel::setTunnel, the channel name and
    // the node's port list together. No transaction of its own: a channel
    // rename or retype touches every tunnel on the channel, so the caller
    // opens one step (beginUndoStep) for all of them. A no-op if `nodeId`
    // isn't present.
    void setTunnelNoTransaction (NodeId nodeId, juce::String channel, const std::vector<PortDescriptor>& ports);

    // Note: mirrors GraphModel::setNoteText, its own standalone user
    // gesture, so (like setGroupName above) this opens its own transaction.
    // A no-op if `nodeId` isn't present.
    void setNoteText (NodeId nodeId, juce::String text);

    // Note: mirrors GraphModel::setNoteStyle. fontSize and color commit
    // together as one undo step, so a single color pick or font-size pick
    // never costs two - same "settings-ish edit, one transaction" shape as
    // setGroupName above. A no-op if `nodeId` isn't present.
    void setNoteStyle (NodeId nodeId, int fontSize, juce::String color);

    // Note: mirrors GraphModel::setNoteSize. Width and height commit
    // together as one undo step, one resize-end gesture. A no-op if
    // `nodeId` isn't present.
    void setNoteSize (NodeId nodeId, float width, float height);

    // Meter: mirrors GraphModel::setMeterSize. Width and height commit
    // together as one undo step, one resize-end gesture. A no-op if
    // `nodeId` isn't present.
    void setMeterSize (NodeId nodeId, float width, float height);

    // PianoRoll: mirrors GraphModel::setPianoRollSize. Same one-undo-step
    // contract as setMeterSize above.
    void setPianoRollSize (NodeId nodeId, float width, float height);

    // PianoRoll: mirrors GraphModel::setPianoRollScroll. View state, so it
    // writes with no undo manager and opens no transaction: scrolling must
    // never add an undo step. It still reaches the saved file.
    void setPianoRollScroll (NodeId nodeId, float x, float y);

    // Mirrors GraphModel::setEditorView. View state, same no-undo contract
    // as setPianoRollScroll. An empty string removes the property.
    void setEditorView (NodeId nodeId, const juce::String& view);

    // M10: project-wide tempo, stored directly on the root tree rather than
    // per-node (see TransportState's own class comment for why one shared
    // value, not per-pattern). Undoable, matching setParam()'s contract.
    void setTempo (double bpm);
    [[nodiscard]] double getTempo() const;

    // M-MIDI.6: a persisted mirror of Source/Midi/MidiMappingManager.h's
    // MidiMapping struct — plain types only (messageType as a raw int, not
    // MidiMappingMessageType). Persistence/ has no dependency on Source/
    // Midi/, same decoupling GraphModel::MidiModulationRoute already
    // established for Graph/ (see its own comment in GraphModel.h) — the
    // translation to/from the real MidiMapping type is ProjectController's
    // job (persistMidiMappings/loadPersistedMidiMappings), the same way it
    // already translates GraphModel::MidiModulationRoute.
    struct PersistedMidiMapping
    {
        uint32_t id = 0;
        juce::String deviceIdentifier;
        int channel = 0;
        int messageType = 0;
        int number = 0;
        NodeId targetNodeId = invalidNodeId;
        uint32_t targetParamId = 0;

        // Post-M-MIDI.11 addition: mirrors MidiMapping::targetKind (raw int,
        // same reasoning as messageType above) and MidiMapping::targetPortId.
        // targetPortId is meaningless (0) unless targetKind is the
        // switchInput value.
        int targetKind = 0;
        uint32_t targetPortId = 0;

        float amount = 0.0f;
        bool unipolar = false;

        // M-MIDI.9: mirrors MidiMapping::takeoverMode (raw int, same
        // Persistence/-has-no-Source/Midi/-dependency reasoning as
        // messageType above) and MidiMapping::relative. relativeAccumulated
        // has no mirror here at all - runtime-only, see its own comment.
        int takeoverMode = 0;
        bool relative = false;

        // M-MIDI.10: mirrors MidiMapping::momentary.
        bool momentary = false;
    };

    // Root-level children, stored alongside Node/Edge — a mapping isn't
    // owned by one node the way a Port/Param is (it merely references one
    // via targetNodeId, same as an Edge references two). Replaces the
    // ENTIRE list wholesale, one undo step per call — same "no meaningful
    // diff, just replace" contract as setMidiNotes/setAudioLoopTracks,
    // since a mapping-list change (new capture, amount/unipolar edit) has
    // no incrementally-diffable id scheme from here. Callers control how
    // often this runs: MainComponent calls it only at commit-worthy
    // moments (capture, amount/unipolar COMMIT) — never for a live-preview
    // knob-drag tick, or every pointer-move would cost its own undo step
    // (see MidiMappingManager::previewMappingAmount's own comment).
    void setMidiMappings (const std::vector<PersistedMidiMapping>& mappings);

    // Reads the tree's current MidiMapping children back out — used to
    // rehydrate MidiMappingManager's in-memory list (itself deliberately
    // not ValueTree-backed, see its own class comment) after a project
    // load, undo, or redo.
    [[nodiscard]] std::vector<PersistedMidiMapping> getMidiMappings() const;

    // Arrangement panel: a persisted mirror of Source/Arrangement/
    // ArrangementTypes.h's ArrangementState, plain types only (kinds as raw
    // ints), same decoupling PersistedMidiMapping follows. Translation to
    // and from the real type is ProjectController's job.
    struct PersistedArrangement
    {
        struct Clip
        {
            uint32_t id = 0;
            juce::String name;
            juce::String colour;         // "#rrggbb"
            double start = 0.0;
            double length = 4.0;
            int kind = 2;
            uint32_t port = 0;
            struct Point { double offset = 0.0; double value = 0.5; double tension = 0.0; };
            std::vector<Point> points;   // automation lanes only
        };
        struct Lane
        {
            int kind = 0;                // 0 switch, 1 automation
            NodeId nodeId = invalidNodeId;
            uint32_t paramId = 0;        // automation lanes only
            int height = 0;              // panel display only, 0 = default
            bool collapsed = false;
            juce::String colour;         // "#rrggbb"
            std::vector<Clip> clips;
        };
        struct Marker { uint32_t id = 0; juce::String name; juce::String colour; double start = 0.0; };
        struct TempoPoint { uint32_t id = 0; double start = 0.0; double bpm = 120.0; bool ramp = false; };
        struct Meter { uint32_t id = 0; int bar = 1; int numerator = 4; int denominator = 4; };

        std::vector<Lane> lanes;
        std::vector<Marker> markers;
        std::vector<TempoPoint> tempoPoints;
        std::vector<Meter> meters;
        int beatsPerBar = 4;
        int beatUnit = 4;
        bool tempoLaneShown = false;     // panel display only, see ArrangementState
        bool meterRowShown = false;
        double songEnd = 0.0;
        bool loopEnabled = false;
        double loopStart = 0.0;
        double loopEnd = 0.0;
        int snap = 0;
        uint32_t nextId = 1;
    };

    // One root-level Arrangement child, wholesale replaced in one undo step
    // (the same shape setMidiSwitchState uses). An empty arrangement removes
    // the child, so a project that never used the panel saves no trace of it.
    void setArrangement (const PersistedArrangement& arrangement);

    // setArrangement without beginNewTransaction(), for callers folding the
    // write into a transaction they already opened (removeNode pruning a
    // deleted switch's lane).
    void setArrangementNoTransaction (const PersistedArrangement& arrangement);

    // A tree without an Arrangement child reads back as empty.
    [[nodiscard]] PersistedArrangement getArrangement() const;

    // The Arrangement panel's Live switch: true plays the graph as if the
    // arrangement were empty. A root property, not part of the Arrangement
    // child, so undoing an arrangement edit never flips it. Saved with the
    // project, never undo-tracked, like setPianoRollScroll.
    void setArrangementLive (bool live);
    [[nodiscard]] bool getArrangementLive() const;

    // --- Sync with a GraphModel ---
    // Rebuilds `model` from the tree's current contents (clears it first).
    // Edge ids are restored exactly via GraphModel::restoreEdge() — see the
    // DESIGN NOTE on that method. `keepLiveNodeIds` is forwarded to
    // GraphModel::clear(): those plugin nodes keep their live processor.
    void loadInto (GraphModel& model, const std::unordered_set<NodeId>& keepLiveNodeIds = {}) const;

    // Delta helpers for ProjectController's structural undo fast path.
    // Both read the tree directly (not nodeIndex/edgeIndex).
    [[nodiscard]] std::optional<NodeDescriptor> getNodeDescriptorFromTree (NodeId nodeId) const;
    // Restores one tree Edge into `model` with the cycle check on; false if
    // the tree has no such edge or the model rejects it.
    [[nodiscard]] bool restoreEdgeInto (GraphModel& model, EdgeId edgeId) const;
    // The tree's copy of one edge, for the per-node undo delta's edge
    // amount/polarity restore. Read through edgeIndex, which undo()/redo()
    // rebuild before returning.
    [[nodiscard]] std::optional<Edge> getEdgeFromTree (EdgeId edgeId) const;

    // Discards the tree's current contents and rewrites them from `model`.
    // Not undoable — a snapshot operation for tests and, from M8, initial
    // load of a project file.
    void saveFrom (const GraphModel& model);

    // File > New Project (§8, M10 polish follow-up): discards the tree's
    // current contents down to a genuinely empty root, same clearTree() a
    // GraphModel-driven saveFrom() also starts from, but with no model to
    // rebuild from afterward — the caller (ProjectController::newProject())
    // repopulates it itself via ordinary addNode()/connect() calls, the same
    // "build the default Output+Mixer starting point" step the constructor
    // already does for a brand new ProjectController. Not undoable, same
    // "snapshot operation" contract saveFrom() already has.
    void resetToEmpty();

    // --- Undo/redo ---
    void undo();
    void redo();
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;

    // --- Serialisation (groundwork for M8) ---
    [[nodiscard]] juce::String toXmlString() const;
    // On success the tree is replaced and the undo history cleared; on
    // failure nothing changes.
    [[nodiscard]] bool fromXmlString (const juce::String& xml);

    // Node presets: a public wrapper around the same single-node ValueTree
    // round-trip this class already uses internally for every Node child in
    // the project tree (nodeDescriptorToVT/FromVT, ProjectState.cpp) — exposed
    // so ProjectController's saveNodeAsPreset/createNodeFromPreset can
    // (de)serialize ONE node's full descriptor to/from a standalone preset
    // file without duplicating this mapping. The underlying functions
    // themselves are untouched (still file-private) — these just forward.
    [[nodiscard]] static juce::ValueTree nodeDescriptorToValueTree (const NodeDescriptor& d);
    [[nodiscard]] static NodeDescriptor nodeDescriptorFromValueTree (const juce::ValueTree& vt);

    // Rewrites params saved by an older Loom in place, under `root`'s <Node>
    // children. Each rule only matches the old shape, so running this twice
    // is a no-op:
    //  - Gain units pass: Gain, Sampler/Oscillator Gain, Compressor Makeup,
    //    the old Saturation's Output, Stereo Trim and Recorder Input Gain were linear
    //    amplitude. Value and reset go to dB, range to the processor's own
    //    DecibelRange. Matched by the exact old {0, max} linear range.
    //  - CurveLfo/Noise synced Rate was a stepped index into the 1/32..16/1
    //    division table. Value and reset go to that division's beat length,
    //    range to {0.25, 64}, stepped off. Matched by paramStepped.
    //  - Delay's "Dry/Wet" is named "Mix", like every other effect.
    //  - Reverb saved before its FDN engine lacks Decay, Low Cut Freq,
    //    High Cut Freq and Modulation. They are appended at their defaults,
    //    except Decay, derived from Room Size. Matched by Decay's absence.
    //  - Filter and Parametric EQ saved before Auto Gain lack its param.
    //    It is appended off, matched by its id's absence.
    // A Group knob mirroring a rewritten param is resynced from it.
    // Shared by fromXmlString() and the node-preset loaders (a preset file
    // has the same <Node> children shape). Returns how many it rewrote.
    static int migrateLegacyParams (juce::ValueTree& root);

    // Rewrites every NodeKind::RetiredSaturation <Node> (the removed tanh
    // Saturation) under `root` as a NodeKind::Saturation in Soft mode, Auto
    // Gain off: Drive goes to dB, the old tanh(drive) normalization becomes
    // Output Gain make-up, Mix carries over and Oversample on becomes 4x
    // IIR. Old param and port ids are renumbered everywhere they appear:
    // edges, control ports, MIDI mappings, arrangement lanes and clips,
    // and Group knobs, which are resynced. Run after migrateLegacyParams,
    // which turns the old linear Output Gain into dB first. Same callers.
    // Returns how many nodes it rewrote.
    static int migrateRetiredSaturationNodes (juce::ValueTree& root);

    // Adds CurveLfoProcessor::makeOneShotParams() to every CurveLfo <Node>
    // saved before they existed, at their defaults, so the controls show.
    // Same callers as migrateLegacyParams. Returns how many it added.
    static int addMissingCurveLfoParams (juce::ValueTree& root);

    // Adds AudioSwitchProcessor::makeFadeParam() to every AudioSwitch <Node>
    // saved before the Fade knob existed, at its 8ms default, which is the
    // old fixed crossfade. Same callers as migrateLegacyParams.
    static int addMissingAudioSwitchParams (juce::ValueTree& root);

    // Adds MidiOutputProcessor::makeOffsetParam() to every MidiOutput <Node>
    // saved before the Offset trim existed, at its 0 ms default. Same
    // callers as migrateLegacyParams.
    static int addMissingMidiOutputParams (juce::ValueTree& root);

    // Adds PianoInputProcessor::makeTimingParam() to every PianoInput <Node>
    // saved before the Timing option existed, at Direct, the old behavior.
    // Same callers as addMissingMidiOutputParams.
    static int addMissingPianoInputParams (juce::ValueTree& root);

    // Adds any of SamplerProcessor::makeAddedParams() a Sampler <Node> is
    // missing, at defaults that play the way the Sampler did before each
    // param existed. Same callers as migrateLegacyParams. Returns how many
    // it added.
    static int addMissingSamplerParams (juce::ValueTree& root);

    // Brings every Meter <Node> to the current Meter descriptor. A save from
    // the seven-view Meter (View range 0..6) is remapped to the five views:
    // Spectrogram opens as Spectrum with Shape Sono, Correlation and Gonio
    // as Stereo. Every param takes the current range and stepping, its value
    // clamped into it, and a param the save lacks is appended at its
    // default. Same callers as migrateLegacyParams. Returns how many nodes
    // it changed.
    static int migrateMeterParams (juce::ValueTree& root);

    // Adds ScaleFitProcessor's Snap/Degrees params (at their no-op defaults)
    // and Key/Chord ports to every ScaleFit <Node> saved before they
    // existed. Same callers as migrateLegacyParams. Returns how many
    // params and ports it added.
    static int addMissingScaleFitParts (juce::ValueTree& root);

    // Adds PianoRollProcessor's MIDI In port and Arm param (off) to every
    // PianoRoll <Node> saved before Piano Roll v2. Same callers as
    // addMissingScaleFitParts. Returns how many parts it added.
    static int addMissingPianoRollParts (juce::ValueTree& root);

    // Drops every Group param mirror whose source no longer resolves: the
    // source node or its param is gone. An older version left one on an outer Group
    // when a nested exposure was turned off, and the normal toggle cannot
    // reach it. A dropped mirror's own Control In port and the edges into
    // it go too. Repeats until stable, since a dropped mirror may itself
    // have been exposed further out. Returns how many mirrors it dropped.
    static int dropDeadGroupMirrors (juce::ValueTree& root);

    // Group presets: the same public-wrapper precedent as
    // nodeDescriptorToValueTree/FromValueTree just above, for a single Edge
    // instead of a single Node — exposes the same per-edge ValueTree shape
    // connectImpl() already builds internally (ProjectState.cpp) so
    // ProjectController::saveGroupAsPreset/createGroupFromPreset can
    // (de)serialize a captured internal edge to/from a standalone group
    // preset file without duplicating that mapping. Today edge serialisation
    // only exists as that private connectImpl helper; these are the first
    // public entry points for it.
    [[nodiscard]] static juce::ValueTree edgeToValueTree (const Edge& e);
    [[nodiscard]] static Edge edgeFromValueTree (const juce::ValueTree& vt);

    [[nodiscard]] juce::ValueTree& getTree() noexcept { return tree; }
    [[nodiscard]] const juce::ValueTree& getTree() const noexcept { return tree; }

private:
    juce::ValueTree tree { "LoomProject" };
    juce::UndoManager undoManager;

    // Id -> ValueTree lookup, kept in sync on every node/edge insert and
    // removal - replaces the O(N) "scan every direct child of tree
    // comparing its id property" idiom every mutator below used to run.
    // GraphModel's own descriptors/edges maps are the precedent this
    // mirrors. Never pruned on removal beyond erase() - NodeId/EdgeId are
    // monotonic and never reused within a session, so a stale entry is
    // simply never looked up again.
    std::unordered_map<NodeId, juce::ValueTree> nodeIndex;
    std::unordered_map<EdgeId, juce::ValueTree> edgeIndex;

    void clearTree();

    // Clears and repopulates nodeIndex/edgeIndex by scanning tree's direct
    // children once - called whenever `tree` is replaced wholesale
    // (fromXmlString, clearTree) rather than incrementally mutated.
    void rebuildIndices();

    // Detaches EVERY existing <Node> child carrying `id` and drops the index
    // entry, so the append that follows can only ever leave one. The tree
    // scan is deliberate rather than a plain nodeIndex lookup: the index
    // holds one entry per id, so it cannot see (or remove) a second child
    // that has already slipped in, and self-healing here is what keeps a
    // pre-existing stray from surviving another save. O(children), only on
    // a node insert - never in a render or per-block path.
    //
    // Load-bearing, not hygiene: two <Node> children under one id used to
    // reach GraphModel::addLiveNode() twice on the next open, where
    // juce::AudioProcessorGraph rejects the second by destroying the
    // processor it was handed, and the app died silently on a use-after-
    // free. See GraphModel::addLiveNode()'s own comment.
    void detachNodeChildren (NodeId id);

    // Drops every <Node> child whose id duplicates a LATER one, keeping the
    // last - the child that rebuildIndices() already treats as
    // authoritative, and (for a file corrupted by the duplicate-then-mirror
    // bug this guards against) the one every edit after the duplication
    // actually landed on. Repairs an already-corrupt file in place on load,
    // so the next save writes a clean one. Returns how many it dropped.
    int dropDuplicateNodeChildren();

    // A Mixer saved before the per-channel record buttons existed has no
    // "Rec N" params, so its strips would show no R button. Appends one,
    // off, for every input that lacks it. Load-time repair, not undoable.
    // Returns how many it added.
    int addMissingMixerRecordParams();

    void setParamImpl (NodeId nodeId, uint32_t paramId, float value);
    [[nodiscard]] bool isViewStateParamOf (NodeId nodeId, uint32_t paramId) const;
    void disconnectImpl (EdgeId edgeId);
    void removeNodeImpl (NodeId id);
    void setNodePortsImpl (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                           const std::vector<PluginBusDescriptor>& buses);
    void setNodePortsAndParamsImpl (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                    const std::vector<ParamDescriptor>& params);
    void connectImpl (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount,
                      bool unipolar);
    void setMidiNotesImpl (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProjectState)
};

} // namespace loom
