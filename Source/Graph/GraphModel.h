#pragma once

#include "GraphTypes.h"
#include "GraphModelTypes.h"
#include "ModulationRouter.h"
#include "TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <map>
#include <memory>
#include <optional>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace loom
{

class LoomProcessorGraph;   // Render/LoomProcessorGraph.h, see `graph`'s DESIGN NOTE
class LevelTapProcessor;
class ScaleFitProcessor;
class MidiSplitterProcessor;
class MidiReleaseProcessor;
class MidiStateTracker;
using MidiHeldNotes = MidiStateTracker;

/**
    Thin metadata and validation layer, owning a juce::AudioProcessorGraph.

    From M3: every mutator also drives the live graph. addNode() creates the
    real AudioProcessor through the kind's registry entry (NodeKindTraits::
    createProcessor, Source/Nodes/<Kind>Traits.cpp) and adds it under a NodeID derived from NodeId;
    connect()/restoreEdge() translate a logical port-to-port connection into
    one juce::AudioProcessorGraph::Connection per audio channel (see
    audioChannelRangeForPort); setParam() pushes the clamped value into the
    live processor via ParameterizedNode, in addition to updating the
    descriptor. A NodeKind with no live implementation (Group, Note, an
    empty PluginInstance) simply gets no live processor — it
    exists only as metadata, matching the same "don't crash on an
    unimplemented kind" precedent addNode() already established in M1.

    From M4: NodeKind::FeedbackDelay is a special case of the above — one
    logical node backed by *two* live AudioProcessorGraph nodes (see
    addLiveFeedbackDelayNode and Source/Nodes/FeedbackDelayProcessor.h for
    why a single node can't work), and connect()/restoreEdge() additionally
    run Tarjan's SCC (wouldCreateInvalidCycle) to reject any proposed edge
    that would close a cycle not containing a FeedbackDelay node, per §4.2.

    From M5: NodeKind::PluginInstance is another special case — its live
    juce::AudioPluginInstance is built externally (PluginHost) and handed in
    via addPluginNode() rather than through NodeKindTraits::createProcessor, since
    scanning/instantiating a real plugin is its own concern (see
    Source/PluginHosting/PluginHost.h). Everything downstream of that —
    wiring, removal — treats it like any other live node; ProjectController
    owns the plugin-specific behavior (parameter sync, editor windows) on
    top. setParam() itself does need to know: a PluginInstance's processor
    never implements ParameterizedNode, so setParam() falls back to indexing
    straight into juce::AudioProcessor::getParameters() (paramId doubles as
    that array's index — see buildPluginDescriptor) for any node that isn't
    one, rather than silently no-op'ing on the plugin's actual parameter.

    GraphModel is deliberately independent of ProjectState/ValueTree (§3.1) —
    see the DESIGN NOTE on ProjectState for why the two aren't wired together
    yet. GraphModel is the validated, queryable cache — now backed by a real,
    playing AudioProcessorGraph — that both the native-function bridge and
    LoomAudioEngine read from.
*/
class GraphModel
{
public:
    GraphModel();
    ~GraphModel();

    // --- Node management ---
    // The caller supplies the id (descriptor.id) — GraphModel does not
    // generate node ids, only edge ids (see connect() below). The returned
    // id is therefore just descriptor.id echoed back, so unlike connect() it
    // is not [[nodiscard]] — most callers already have it.
    NodeId addNode (NodeDescriptor descriptor);

    // M5: addNode() only knows how to build a live processor for the kinds
    // NodeKindTraits::createProcessor covers — a PluginInstance's processor is built
    // externally (PluginHost::loadPlugin) since it needs a real plugin scan/
    // instantiate step this class has no business doing itself. Takes
    // ownership and adds it to the live graph exactly like addNode() would,
    // just skipping the factory step. `instance` may be null (a descriptor
    // recorded with no live processor), matching every other NodeKind's
    // "metadata-only" precedent (no createProcessor hook).
    NodeId addPluginNode (NodeDescriptor descriptor, std::unique_ptr<juce::AudioPluginInstance> instance);

    // M9, §5.3/§8: swaps the live processor behind an *existing* node id for
    // a new one, leaving descriptors/edges/canvas position untouched —
    // unlike removeNode()+addPluginNode(), which would also drop the node's
    // topology. For ProjectController::restartPlugin() to hand a crashed
    // SandboxedPluginNode's replacement back into the live graph without
    // losing the edges connected to it. Safe to call while a real
    // AudioDeviceManager is driving this graph's processBlock() from
    // another thread — graph.removeNode()/addNode() already are (every
    // other topology mutation in this class already relies on that, e.g.
    // connect()/disconnect() while playing). A no-op if `id` isn't a
    // currently-live node. `instance` may be null, matching addPluginNode's
    // own "metadata survives even with no live processor" contract.
    void replaceLiveProcessor (NodeId id, std::unique_ptr<juce::AudioPluginInstance> instance);

    void removeNode (NodeId id);

    // --- Edge management ---
    // Returns invalidEdgeId (0) if `from`/`to` don't exist, the named ports
    // don't exist or face the wrong direction, the port kinds don't match, or
    // the edge would create a cycle not broken by a FeedbackDelay node
    // (§4.2, checked via Tarjan's SCC in wouldCreateInvalidCycle) — the
    // reason is logged, not thrown, so a UI drag-to-invalid-target doesn't
    // need exception handling. This is a deliberate departure from §3's
    // literal signature (which throws GraphError::CycleWithoutFeedbackDelay):
    // every other rejection reason in this function already used the
    // return-invalidEdgeId-and-log convention for exactly this reason, and a
    // cycle rejection is just one more entry in the same list of "the user
    // tried an invalid connection," not a distinct failure class. GraphModel
    // assigns the id.
    [[nodiscard]] EdgeId connect (NodeId from, PortId fromPort, NodeId to, PortId toPort);
    void disconnect (EdgeId id);

    // Re-inserts an edge with a caller-specified id instead of assigning a
    // new one, running the same port/direction/kind validation as connect().
    // For ProjectState::loadInto() to restore prior state *exactly* (M1's
    // acceptance criterion) rather than merely restoring the same topology
    // under different ids — React Flow keys edge components by id, so a
    // silently reassigned id would force needless remounts after every
    // undo/redo. Advances the internal id counter past `id` so subsequent
    // connect() calls can't collide with it. Returns false (and logs) on the
    // same validation failures as connect(). `amount`/`unipolar` restore a
    // Control edge's persisted modulation depth/polarity directly (unlike
    // connect(), which always starts a fresh edge at 0/bipolar — see
    // Edge::amount/Edge::unipolar's own comments) so undo/redo/project-load
    // don't silently reset every modulation connection back to inert/bipolar.
    bool restoreEdge (EdgeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount = 0.0f,
                       bool unipolar = false, bool skipCycleCheck = false);

    // Runs Tarjan's SCC once over the whole graph and rejects (logs +
    // disconnects) every non-Control edge inside an illegal
    // strongly-connected component - the batch counterpart to per-edge
    // wouldCreateInvalidCycle checks, meant to be called once after a
    // restoreEdge(..., skipCycleCheck = true) batch, not per edge. See
    // ProjectState::loadInto()'s own comment for why the check must run
    // once, after every edge is in, rather than once per restored edge.
    void rejectIllegalCyclesAfterBatchRestore();

    // Re-resolves and rewires the live connection of every edge touching one
    // of `nodeIds`, then republishes Control routes. For a partial undo
    // rebuild that rebuilt a Group's GroupInput or GroupOutput while the
    // Group, and its outside edges, survived: those edges are wired through
    // the child's graph node, which went away with it.
    void rewireEdgesTouching (const std::unordered_set<NodeId>& nodeIds);

    using MixerInputGrowth = loom::MixerInputGrowth;

    // Explicit +/- input buttons pass: adding/removing a Mixer input is an
    // explicit user gesture (a "+"/"✕" button on the node, mirroring
    // MidiSwitch's own addMidiSwitchInput/removeMidiSwitchInput and Macro's
    // addMacroKnob/removeMacroKnob) rather than the old maybeGrowMixerInput's
    // implicit auto-grow-on-connect — connecting into a Mixer's last free
    // input no longer mints a new one as a side effect.
    //
    // See MixerProcessor's own class comment for why its live bus is always
    // fixed at maximum capacity — adding here never renegotiates the live
    // processor's bus layout, only which of its already-existing channels
    // the NodeDescriptor currently exposes as a port. Appends a new input
    // PortDescriptor + Level + Mute ParamDescriptor (ids dense/positional,
    // input N is port id 2N-1/Level id N/Mute id muteParamBase+N — see
    // MixerProcessor.h) and returns all three. nullopt (logged) for an
    // unknown node, a non-Mixer kind, or a node already at
    // MixerProcessor::maxInputs.
    [[nodiscard]] std::optional<MixerInputGrowth> addMixerInput (NodeId id);

    // Removes audio input `portId`. Unlike MidiSwitch's own removal (an
    // input's id/live node are permanent, only its DISPLAY NAME renumbers),
    // a Mixer input's port id, Level id, Mute id, AND its live channel pair
    // are all derived from cumulative PORT-ARRAY POSITION, not the port's
    // own id (see GraphModel.cpp's audioChannelRangeForPort and
    // MixerProcessor.h's own class comment) — so removing anything but the
    // last input fully renumbers every surviving input after it: new port/
    // Level/Mute ids, new live channel pair, any of ITS OWN edges (the
    // audio edge into it, and a Control edge into its Level's own "mod"
    // port, if any) re-pointed at the new id and re-wired live. This was a
    // deliberate scope decision, confirmed with the user before
    // implementing — the simpler alternative (only the last input can ever
    // be removed, no renumbering needed at all) was explicitly turned down
    // in favor of this fuller, more flexible behavior. Refuses (returns
    // false, logged) for an unknown node, a non-Mixer kind, an unknown port
    // id, or a node already at MixerProcessor::minInputs — a mixer needs at
    // least two inputs to be worth having at all.
    [[nodiscard]] bool removeMixerInput (NodeId id, PortId portId);

    // MidiSwitch: explicit +/- input buttons pass, the same shape as
    // addMixerInput/removeMixerInput above except an input's id here is
    // PERMANENT rather than renumbered on removal — see the two methods
    // below for why MidiSwitch needs that different contract.
    //
    // Deliberately does NOT renumber surviving inputs' ids the way
    // removeMacroKnob renumbers knobs: a MidiSwitch input's id is baked into
    // its own hidden live MidiSwitchInputProcessor's constructor (slotIndex
    // = id - 1, see addLiveMidiSwitchNode) and into any Rotation step/Random
    // weight entry that references it, so renumbering a survivor would mean
    // tearing down and rebuilding its live graph node (a real
    // AudioProcessorGraph mutation) purely to keep the numbering tidy — not
    // worth it when a MidiSwitch input, unlike a Macro knob, has no
    // per-input param whose id needs to match. Instead, an input's id is
    // permanent for its own lifetime; addMidiSwitchInput reuses the lowest
    // currently-unused id in [1, MidiSwitchState::maxInputs] (so a
    // remove-then-add cycle can't exhaust the id space), and removal simply
    // renumbers survivors' DISPLAY NAMES ("MIDI In 1".."MIDI In N", cosmetic
    // only, in port-list order) back to a clean, gapless sequence.
    //
    // The new id is chosen independently of the node's other ports (i.e. it
    // may numerically collide with the fixed "MIDI Out" port's own id) —
    // safe, since every port lookup in this codebase keys on (id,
    // direction) together (see findPort), never id alone, and this also
    // sidesteps a latent capacity bug the old maxPortId+1-based growth had:
    // that scheme counted the MIDI Out port's id against the 8-slot cap too,
    // so the 8th real input could be minted with an id whose slotIndex fell
    // outside MidiSwitchState::maxInputs and silently never got a working
    // live node at all.

    // Adds one Midi-In input, constructing and registering its own hidden
    // live MidiSwitchInputProcessor graph node immediately (safe to do while
    // the graph may already be running, same contract every other
    // connect()/disconnect() call relies on) and re-publishing the live
    // processor's schedule so the new input is immediately selectable (see
    // republishMidiSwitchSchedule). nullopt (logged) for an unknown node, a
    // non-MidiSwitch kind, or a node already at MidiSwitchState::maxInputs.
    [[nodiscard]] std::optional<PortDescriptor> addMidiSwitchInput (NodeId id);

    // Removes Midi-In input `portId`: drops any edge wired into it (via
    // setNodePorts's own orphaned-port cleanup), tears down its hidden live
    // graph node, prunes any Rotation step/Random weight entry that
    // referenced it (not just cosmetic — MidiSwitchOutputProcessor::
    // resolveNextInput picks directly off those arrays with no cross-check
    // against which inputs still exist, so a stale entry could resolve to a
    // port whose live node is already gone), and re-publishes the live
    // schedule with the updated input set. Refuses (returns false, logged)
    // for an unknown node, a non-MidiSwitch kind, an unknown port id, or a
    // node already at MidiSwitchState::minInputs — a switcher needs at least
    // two inputs to have anything to switch between.
    [[nodiscard]] bool removeMidiSwitchInput (NodeId id, PortId portId);

    // AudioSwitch: addMidiSwitchInput/removeMidiSwitchInput's exact
    // analogue — same stable-id, lowest-free-id-reuse, no-renumbering-on-
    // removal contract and the same reasoning for it (Rotation/Weights
    // entries reference a PortId directly and must survive an unrelated
    // input's removal with no remap pass). Simpler than the MidiSwitch
    // pair in one respect: no hidden live graph node to construct/tear
    // down (see GraphTypes.h's NodeKind::AudioSwitch comment) — adding/
    // removing an input here is purely NodeDescriptor::ports bookkeeping
    // plus a schedule republish; the live channel range for the new/
    // removed id is already handled by audioChannelRangeForPort's own
    // NodeKind::AudioSwitch branch, id-derived, needing no per-call setup.
    // nullopt/false (logged) for an unknown node, a non-AudioSwitch kind,
    // an unknown port id (remove only), or the cap/floor
    // (AudioSwitchProcessor::maxInputs/minInputs).
    [[nodiscard]] std::optional<PortDescriptor> addAudioSwitchInput (NodeId id);
    [[nodiscard]] bool removeAudioSwitchInput (NodeId id, PortId portId);

    using MacroKnobGrowth = loom::MacroKnobGrowth;

    // Macro node: appends one knob (a Control Out PortDescriptor + its
    // ParamDescriptor) to `id`, wires the new knob's router-owned output
    // cell into the live MacroProcessor, and returns both descriptors.
    // nullopt (a silent no-op, same convention as every other rejection in
    // this class) for an unknown node, a non-Macro kind, or a node already
    // at MacroProcessor::maxKnobs.
    //
    // Deliberately NOT an implicit auto-grow-on-connect hook the way
    // Mixer's/MidiSwitch's inputs used to grow (see addMixerInput's own doc
    // comment above): a Macro knob is added by an explicit user action (a
    // "+ Add Knob" button) — the knobs ARE this node's content, so minting
    // one silently on connect would be surprising rather than convenient.
    [[nodiscard]] std::optional<MacroKnobGrowth> addMacroKnob (NodeId id);

    // Macro node: removes knob `knobIndex` (1-based — its Control Out port
    // AND its param, which share that number as their id) from `id`,
    // dropping any edge wired into that port first, exactly the way
    // setNodePorts's own contract already handles a port that no longer
    // exists. Refuses (returns false, logged) for an unknown node, a
    // non-Macro kind, an unknown knob index, or the node's LAST remaining
    // knob — a Macro with no knobs at all would be an unusable, unrecoverable
    // empty box, so one is the floor, matching the node's own "starts with
    // exactly one knob" contract.
    [[nodiscard]] bool removeMacroKnob (NodeId id, int knobIndex);

    // Macro node: renames knob `knobIndex` (1-based) — both its own
    // ParamDescriptor::name (what the knob is labeled) and its matching
    // Control Out PortDescriptor::name (what the modulation output is
    // labeled), kept in lockstep so the two never disagree on what one knob
    // is called. Returns false for an unknown node/kind/knob index. This is
    // the first place a ParamDescriptor's name is user-editable at all —
    // every other node's param names are fixed at buildDescriptor time.
    [[nodiscard]] bool renameMacroKnob (NodeId id, int knobIndex, juce::String name);

    // Macro node: renames the node itself (NodeDescriptor::name, shared with
    // NodeKind::Group — see its own comment). Silently ignores an unknown
    // node or a non-Macro kind, same contract as setGroupName.
    void setMacroName (NodeId id, juce::String name);

    // Math node: appends input N+1 (its "In N+1" param plus the Control In
    // port already mapped onto it, both id N+1 - see MathProcessor.h).
    // false for an unknown node, a non-Math kind or one at maxInputs.
    [[nodiscard]] bool addMathInput (NodeId id);

    // Math node: drops the HIGHEST input only, so no surviving input is
    // renumbered and no wire is re-pointed; any edge into the dropped port
    // goes with it (setNodePorts's orphaned-port rule). false for an
    // unknown node, a non-Math kind or one at minInputs.
    [[nodiscard]] bool removeMathInput (NodeId id);

    // Math node: how many inputs `desc` currently declares (its In params).
    [[nodiscard]] static int mathInputCount (const NodeDescriptor& desc) noexcept;

    // MIDI Splitter: appends MIDI Out N+1 with its Key/Velocity/Channel
    // params and its hidden live output node. false for an unknown node, a
    // non-MidiSplitter kind or one at maxOutputs.
    [[nodiscard]] bool addMidiSplitterOutput (NodeId id);

    // MIDI Splitter: drops one output. Outputs are positional (Out N is port
    // N, params base + N), so every later output shifts down one, the same
    // renumber-and-rewire removeAudioLoopTrack does: every output edge is
    // unwired, survivors are re-pointed and rewired, the removed output's
    // edges are erased. The trailing hidden node goes. false for an unknown
    // node/port or one at minOutputs.
    [[nodiscard]] bool removeMidiSplitterOutput (NodeId id, PortId portId);

    // MIDI Splitter: the graph NodeID of one MIDI Out port's hidden
    // MidiSplitterOutputProcessor. Same packing as
    // toMidiSwitchInputGraphNodeId; a NodeId belongs to one kind, so the
    // two never collide. Public for tests.
    static juce::AudioProcessorGraph::NodeID toMidiSplitterOutputGraphNodeId (NodeId id, PortId outputPortId) noexcept;

    using ButtonMacroButtonGrowth = loom::ButtonMacroButtonGrowth;

    // Button Macro node: appends one button (its own ButtonMacroButton entry
    // plus a Control Out + Midi Out port pair), constructs and registers its
    // own hidden live ButtonMacroButtonProcessor graph node immediately
    // (safe while the graph may already be running, same contract every
    // other connect()/disconnect() call relies on), and wires that
    // processor's Control Out cell. Unlike a Macro knob's dense/positional
    // ids (renumbered on removal), a button's id is PERMANENT for its own
    // lifetime — reuses the lowest currently-unused id in
    // [1, ButtonMacroButtonProcessor::maxButtons], the same "no per-input
    // param whose id needs to match" reasoning GraphModel.h's own
    // addMidiSwitchInput comment gives for why MidiSwitch's inputs don't
    // renumber either (there is nothing dense here to keep tidy: a button's
    // NAME lives directly on its own ButtonMacroButton entry, not derived
    // from its position). nullopt (logged) for an unknown node, a
    // non-ButtonMacro kind, or a node already at
    // ButtonMacroButtonProcessor::maxButtons.
    [[nodiscard]] std::optional<ButtonMacroButtonGrowth> addButtonMacroButton (NodeId id);

    // Button Macro node: removes button `buttonId`, dropping any edge wired
    // out of either of its two ports first (via setNodePorts's own
    // orphaned-port cleanup) and tearing down its hidden live graph node.
    // Refuses (returns false, logged) for an unknown node, a non-ButtonMacro
    // kind, an unknown button id, or the node's LAST remaining button — a
    // Button Macro with no buttons at all would be an unusable,
    // unrecoverable empty box, so one is the floor, matching Macro's own
    // "starts with exactly one" contract. Never renumbers a survivor's id —
    // see addButtonMacroButton's own comment for why there's nothing dense
    // to keep tidy here.
    [[nodiscard]] bool removeButtonMacroButton (NodeId id, uint32_t buttonId);

    // Button Macro node: renames button `buttonId` — both its own
    // ButtonMacroButton::name and its Control Out PortDescriptor::name are
    // kept in lockstep (the Midi Out port keeps its own distinct "(MIDI)"-
    // suffixed name — see addButtonMacroButton's own port-naming choice),
    // mirroring renameMacroKnob's own port/param lockstep. Returns false for
    // an unknown node/kind/button id.
    [[nodiscard]] bool renameButtonMacroButton (NodeId id, uint32_t buttonId, juce::String name);

    // Button Macro node: writes `down` straight into button `buttonId`'s own
    // live ButtonMacroButtonProcessor — no param system, no undo (see the
    // design spec's "Why button press bypasses the param system"). Resolves
    // the button's live processor by its own reserved graph node id
    // (toButtonMacroButtonGraphNodeId), mirroring queueMidiSwitchInput's own
    // "look up the live processor, hand it straight off" shape. Silently
    // ignores an unknown node, a non-ButtonMacro kind, or an unknown button
    // id — a button press racing a concurrent node/button removal should
    // never crash.
    void pressButtonMacroButton (NodeId id, uint32_t buttonId, bool down);

    // --- Parameter control ---
    // Silently ignores an unknown node or param id — per §2.3, a failure here
    // should not propagate as an error the caller must handle; it should just
    // not corrupt state. Clamps to the param's declared range.
    void setParam (NodeId id, uint32_t paramId, float value);

    // M5: toggles whether a param shows as a macro knob (§6.2). Doesn't
    // touch the live processor — "exposed" is purely a display/UI concern,
    // unlike setParam()'s value, which the live processor cares about.
    // Silently ignores an unknown node/param, same contract as setParam().
    void setParamExposed (NodeId id, uint32_t paramId, bool exposed);

    // Modulation system: creates (enabled=true) or removes (enabled=false)
    // a PortKind::Control input port on `id` for param `paramId`, and sets/
    // clears the param's mappedControlPort accordingly — see
    // ModulationRouter's class comment for how a Control edge into this
    // port then actually reaches the live processor. Returns the affected
    // port on success (the one just added, or the one just removed — the
    // caller already knows which from `enabled`) so ProjectController can
    // mirror it into ProjectState; nullopt (logged) for an unknown node/
    // param, a stepped param (continuously modulating a discrete choice is
    // DSP-unstable — see ParamDescriptor::stepped), or a redundant enable/
    // disable. Disabling drops any edge already wired into the port first
    // (via disconnect(), so it gets the exact same live/republish handling
    // any other user-initiated disconnect does) before removing the port.
    [[nodiscard]] std::optional<PortDescriptor> setControlTarget (NodeId id, uint32_t paramId, bool enabled);

    // Modulation system: sets a Control edge's additive depth (see Edge::
    // amount's own comment), clamped to [-1, 1]. Silently ignores an
    // unknown edge id or one whose source port isn't PortKind::Control.
    void setEdgeAmount (EdgeId id, float amount);

    // O(1) live-preview counterpart - updates the edge's own stored amount
    // (so a later commit/republish sees the right value) and the route's
    // live cell directly, without rebuilding the whole ModulationSnapshot.
    // Mirrors setParam's own map-lookup-plus-atomic-store shape, not
    // republishModulationRoutes()'s full O(E) rebuild. No-op if `id` isn't
    // a Control edge, same guard setEdgeAmount already has.
    void previewEdgeAmount (EdgeId id, float amount);

    // Modulation system: sets a Control edge's polarity (see Edge::unipolar's
    // own comment) — false (bipolar) is the original behaviour, true
    // (unipolar) remaps the source's [-1,1] output to [0,1] before applying
    // `amount`, so the edge only ever pushes its target away from base in one
    // direction. Same unknown-edge/non-Control-source silent-ignore contract
    // as setEdgeAmount.
    void setEdgeUnipolar (EdgeId id, bool unipolar);

    using MidiModulationRoute = loom::MidiModulationRoute;

    // M-MIDI.5: replaces the full set of MIDI-mapping-derived routes and
    // immediately republishes the modulation snapshot (same "rebuild the
    // whole thing" contract every other republishModulationRoutes() trigger
    // already has — connect/disconnect/setEdgeAmount/etc.) — called by
    // ProjectController::syncMidiModulationRoutes whenever MidiMappingManager
    // reports its mapping list changed (a capture, or an amount/unipolar
    // edit). The given list is cached (midiModulationRoutes below) and
    // consulted on EVERY subsequent republishModulationRoutes() call
    // regardless of trigger source, not just when this method itself is
    // called — same "member state, not a one-shot parameter" precedent
    // `edges`/`descriptors` already establish for that method.
    void setMidiModulationRoutes (std::vector<MidiModulationRoute> routes);

    // Bugfix (post-M-MIDI.5): true if (nodeId, paramId) is currently the
    // target of at least one live MIDI-mapping route in midiModulationRoutes
    // below. Needed because such a target has no mappedControlPort at all
    // (see MidiModulationRoute's own comment) - a caller outside GraphModel
    // that only checks mappedControlPort to recognize "is this param a live
    // modulation target" (ProjectController::pollAllNodeState()'s modulation
    // scan, before this fix) silently misses every MIDI-mapped param, so the router's
    // liveValue cell it computes each block never reaches the frontend's
    // knob-dot readout even at full depth. setParam()'s own base-cell-
    // refresh check already needed this identical scan (see its own
    // M-MIDI.5 comment) - factored out here so both call sites share one
    // definition instead of two copies drifting apart.
    [[nodiscard]] bool isMidiModulationTarget (NodeId nodeId, uint32_t paramId) const;

    using AutomationRouteSpec = loom::AutomationRouteSpec;

    // Replaces the set and republishes. A param that loses its lane is put
    // back on its knob value at once, since nothing delivers to it anymore.
    void setAutomationRoutes (std::vector<AutomationRouteSpec> routes);

    // True if an automation lane currently drives (nodeId, paramId). Same
    // role as isMidiModulationTarget for the base-cell refresh, the live
    // value readout and syncPluginParams.
    [[nodiscard]] bool isAutomationTarget (NodeId nodeId, uint32_t paramId) const;

    // Node grouping: exposes (enabled=true) or un-exposes (enabled=false)
    // member node `id`'s param `paramId` as a mirrored knob directly on its
    // parent Group's own descriptor — the "grp" button next to "mod" in
    // ParamKnob. On enable, copies name/range/defaultValue/resetValue/
    // stepped from the source (mappedControlPort deliberately cleared on
    // the copy — an exposed knob is never itself a modulation target, since
    // Control routing doesn't cross a group boundary yet, see AGENTS.md's
    // known-gaps list), mints the next param id on the parent Group's own
    // params list (same "max existing id + 1" convention
    // ProjectController::addGroupPortToTree already uses for ports), and
    // sets `id`'s own param.exposedToGroup. On disable, removes the mirror
    // and clears that flag. Returns the affected ParamDescriptor on success
    // (the new mirror, or the one just removed) so ProjectController can
    // mirror it into ProjectState; nullopt (logged) for an unknown node/
    // param, a node with no valid parent Group, or a redundant enable/
    // disable.
    [[nodiscard]] std::optional<ParamDescriptor> setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled);

    // M11: enables/disables one of a PluginInstance's declared secondary
    // input buses (busIndex > 0 only — bus 0, the main input, always stays
    // enabled and isMain() rejects it). Suspends processing on just this
    // node (AudioProcessor::suspendProcessing, not the whole graph — see
    // AudioProcessorGraph's per-node render op, which clears silence for a
    // suspended node instead of calling processBlock()) while it cycles
    // releaseResources()/Bus::enable()/prepareToPlay(), then calls
    // graph.rebuild() to make the live render sequence pick up the new
    // channel count before resuming. Returns false (no-op) for an unknown
    // node, a node with no live processor, an out-of-range busIndex, bus 0,
    // or a layout the plugin itself rejects (Bus::enable()'s own return).
    // Deliberately does NOT touch the descriptor — unlike setParamExposed,
    // the caller (ProjectController::setPluginBusEnabled) re-derives
    // ports/pluginInputBuses from the now-updated live processor afterwards
    // and pushes them back via setNodePorts(), the same split
    // buildPluginDescriptor/addPluginNode already have.
    [[nodiscard]] bool setPluginBusEnabled (NodeId id, int busIndex, bool enabled);

    // AudioLoop: explicit "+ Add Track" button — the first place in this
    // codebase that grows a live node's bus count via real
    // AudioProcessor::addBus() rather than either pre-allocating a fixed-
    // width bus (Mixer) or toggling an already-declared-but-disabled one
    // (setPluginBusEnabled just above, whose suspend/release/prepare/
    // rebuild dance this reuses verbatim around the addBus() call itself —
    // see AudioLoopProcessor.h's own "dynamic buses" DESIGN NOTE for why
    // that's safe here). Appends a new "Track N Out" PortDescriptor (id
    // 100+N, N = 0-based track count) and an empty AudioLoopTrackDescriptor,
    // in lockstep with the live processor's own addTrackSlot(). nullopt
    // (logged) for an unknown node, a non-AudioLoop kind, a node already at
    // AudioLoopProcessor::maxTracks, or addBus() itself refusing (checked
    // before any descriptor mutation, so a refusal never leaves the
    // descriptor and live processor disagreeing about the track count).
    [[nodiscard]] std::optional<PortDescriptor> addAudioLoopTrack (NodeId id);

    // AudioLoop: explicit "✕ Remove Track" button. Unlike Mixer's inputs
    // (cumulative array-position-derived channels but a fixed-width live
    // bus — see removeMixerInput's own comment) or a plugin's sidechain bus
    // (setPluginBusEnabled just above, which never changes bus COUNT, only
    // enablement), this removes a real bus — but AudioProcessor::removeBus()
    // only ever drops the TRAILING bus (confirmed against the vendored JUCE
    // source — no arbitrary-index removal exists), so removing logical
    // track T is two independent operations: renumber NodeDescriptor::ports/
    // audioLoopTracks (dropping index T, shifting every later track down
    // one position, minting a fresh contiguous "Track N Out" id — the same
    // renumber-and-rewire dance removeMixerInput already established,
    // generalized from ports to whole buses), and separately shrink the
    // live processor by exactly one bus off the end regardless of which
    // logical index T was (see AudioLoopProcessor::removeTrackSlot's own
    // comment for why a JUCE bus carries no identity beyond its position).
    // Refuses (returns false, logged) for an unknown node, a non-AudioLoop
    // kind, an unknown port id, or the node's last remaining track.
    [[nodiscard]] bool removeAudioLoopTrack (NodeId id, PortId trackPortId);

    // M11: descriptor-only counterpart to setPluginBusEnabled — replaces a
    // node's ports/pluginInputBuses wholesale (the caller has already
    // re-derived them from the live processor). Any edge whose fromPort/
    // toPort no longer resolves in the new port list (i.e. it pointed at a
    // bus that just got disabled) is dropped — unwired live first, then
    // erased — matching removeNode()'s "silently drop edges that no longer
    // make sense" precedent rather than leaving dangling metadata. Silently
    // ignores an unknown node, same contract as setParam().
    void setNodePorts (NodeId id, std::vector<PortDescriptor> ports, std::vector<PluginBusDescriptor> buses);

    // Updates canvasPosition. Silently ignores an unknown node, matching
    // setParam()'s contract — a node deleted mid-drag shouldn't throw.
    void setNodePosition (NodeId id, juce::Point<float> position);

    // Overview panel: descriptor-only, like setNodePosition above — never
    // read by GraphModel itself, and never touches live wiring/the Tarjan
    // check, since this is pure UI layout metadata, not topology. Silently
    // ignores an unknown node.
    void setNodeInOverview (NodeId id, bool inOverview);

    // Parallel graph render, audit item A7: plugin nodes only (a no-op on
    // anything else). Updates the descriptor and the renderer's flag.
    void setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly);

    // --- Subgraph freeze (ProjectController::freezeNode) ------------------
    //
    // The freeze set of `target`: the target, then every node upstream of it
    // whose every consumer is already in the set. Upstream follows edges of
    // every kind, Group boundaries (a Group counts as an input side and an
    // output side, so its inside never looks upstream of itself) and Tunnel
    // links. A node that also feeds something outside stays out. Empty for
    // an unknown target.
    [[nodiscard]] std::vector<NodeId> computeFreezeSet (NodeId target) const;

    // Where the target's Audio Out ports live in the graph: one graph node
    // and the channel span [0, numChannels) covering all of them. nullopt
    // when the target has no live Audio Out, or its ports resolve to more
    // than one graph node. requireLive also asks for a live processor with
    // that many outputs, which a render needs; a player does not, so a
    // frozen plugin missing on this machine still plays its loop.
    using FreezeSource = loom::FreezeSource;
    [[nodiscard]] std::optional<FreezeSource> getFreezeSource (NodeId target, bool requireLive = true) const;

    // Plugin delay compensation's latency at the freeze source's output: its
    // own latency plus its slowest input path, as the render plan sums it.
    [[nodiscard]] int getFreezeSourceLatency (NodeId target) const;

    // The graph nodes behind the target's MIDI Out ports, each once. A
    // render captures their MIDI; a player stands in for them, so a frozen
    // target's MIDI Out keeps playing. JUCE gives a node one MIDI pin, so
    // several MIDI Out ports replay as one merged stream.
    [[nodiscard]] std::vector<juce::AudioProcessorGraph::NodeID> getFreezeMidiSources (NodeId target) const;

    // One router cell per Control Out port of the target, in port order:
    // the cell its real source writes and every route reads. A render
    // records them, a player writes them back. Null for a port with no
    // source yet. Message thread (it may create a cell).
    [[nodiscard]] std::vector<SourceValueBlock*> getFreezeControlCells (NodeId target);

    // Descriptor-only writes plus the live side: frozenBy suspends (or
    // resumes) the node's processor so the renderer skips it.
    void setNodeFrozenBy (NodeId id, NodeId frozenBy);
    void setFreezeInfo (NodeId target, const juce::String& file, double startBeats, double lengthBeats,
                        int startBar, int bars);

    // Installs `player` as the target's hidden stand-in and rewires every
    // edge leaving the target onto it. nullptr removes the player and wires
    // the edges back to the real source.
    void setFreezePlayer (NodeId target, std::unique_ptr<juce::AudioProcessor> player);
    [[nodiscard]] bool hasFreezePlayer (NodeId target) const;

    // Every hidden graph node that belongs to node `id` (FeedbackDelay
    // capture, Resampler playback, MidiSwitch inputs, ScaleFit side inputs,
    // Button Macro buttons), found by decoding the reserved id spaces
    // (toMidiSwitchInputGraphNodeId and the rest) rather than by kind, so a
    // new helper in one of them is covered too.
    // Never the freeze player, which plays in the node's place.
    [[nodiscard]] std::vector<juce::AudioProcessor*> getHelperProcessors (NodeId id) const;

    // One temporary capture sink for an offline freeze render, wired from
    // the target's freeze source channels. Null when there is no source.
    // The returned pointer keeps the processor alive even if something
    // clears the graph mid-render (an undo's full rebuild).
    juce::AudioProcessorGraph::Node::Ptr addFreezeCapture (NodeId target, std::unique_ptr<juce::AudioProcessor> capture);
    void removeFreezeCapture();

    // Subgraph freeze: a frozen target's hidden FreezePlayerProcessor, and
    // the one temporary FreezeCaptureProcessor of a running freeze render.
    // A sixth high bit (0x04000000); the capture takes NodeId 0's slot,
    // which no player can hold.
    static juce::AudioProcessorGraph::NodeID toFreezePlayerGraphNodeId (NodeId id) noexcept;
    static juce::AudioProcessorGraph::NodeID freezeCaptureGraphNodeId() noexcept;

    // Overview panel: updates overviewPosition, the Overview canvas's own
    // independent counterpart to setNodePosition's canvasPosition above.
    // Silently ignores an unknown node.
    void setOverviewNodePosition (NodeId id, juce::Point<float> position);

    // Node grouping: reparents `id` (invalidNodeId = root). Descriptor-only,
    // like setParamExposed — never affects live wiring directly, since
    // wireLiveConnection resolves a Group's boundary live connections by
    // walking parentGroupId at (re)wire time, not by caching anything here.
    // Silently ignores an unknown node.
    void setNodeParentGroup (NodeId id, NodeId parentGroupId);

    // Node grouping: renames a Group node's display label. Silently ignores
    // an unknown node or a non-Group kind.
    void setGroupName (NodeId id, juce::String name);

    // Renames any node's own display name (NodeDescriptor::name) — kept
    // separate from setGroupName/setMacroName above (both stay as-is for
    // their own call sites) rather than replacing them, since generalizing
    // the underlying field to every kind still leaves those two call sites
    // free to keep their own kind checks. Silently ignores an unknown node.
    void renameNode (NodeId id, juce::String name);

    // Sets/clears a node's own background accent color (NodeDescriptor::
    // nodeColor) — any node kind, an empty string clears it back to the
    // default node-box look. `color` is a literal hex string, opaque to the
    // backend (no validation/parsing here, same "the frontend owns what the
    // string means" contract NodeDescriptor::noteColor already established,
    // though unlike noteColor this one is a real color value, not a token
    // key — see the context menu's own color-picker comment for why).
    // Silently ignores an unknown node.
    void setNodeColor (NodeId id, juce::String color);

    // Sets NodeDescriptor::editorView, any kind, opaque like nodeColor.
    // Silently ignores an unknown node.
    void setEditorView (NodeId id, juce::String view);

    // M10: setParam()'s counterpart for a PianoRoll node's pattern — updates
    // the descriptor and, if the live processor is a PianoRollProcessor,
    // pushes the new pattern into it (PianoRollProcessor::setPattern).
    // Silently ignores an unknown or non-PianoRoll node, same contract as
    // setParam().
    void setPianoRollPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // Piano Roll v2 phase 4: replaces the node's CC, pitch-bend and mod
    // lanes. Each mod lane owns a Control Out port (portIdForPianoRollLane);
    // ports for removed mod lanes go, with their edges. Returns true when
    // the port list changed. `lanes` must already be sanitized
    // (sanitizePianoRollLanes).
    bool setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes);

    // Same shape as setPianoRollPattern above, for a Sequencer node's step
    // pattern (SequencerProcessor::setPattern). A separate method, not a
    // shared one keyed off kind, matching this codebase's existing
    // precedent of one dedicated hand-off per MIDI-generating node kind
    // rather than a generic abstraction over both.
    void setSequencerPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // Drum Pattern: setSequencerPattern's twin for a DrumPatternProcessor.
    // ProjectController::setDrumPatternSteps validates the hits first.
    void setDrumPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // setPianoRollPattern's counterpart for a MidiRecorder node's captured
    // pattern - descriptor-only, deliberately with NO live-processor push:
    // NodeKind::MidiRecorder's MIDI Out never plays this pattern back (see
    // that enum entry's own comment), so there's nothing on the live
    // MidiRecorderProcessor to push it into. Silently ignores an unknown
    // node id, same contract as setPianoRollPattern.
    void setMidiRecorderPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // MidiSwitch: setSequencerPattern's counterpart for the switch's own
    // mode/grid/rotation/weights — updates the descriptor and, if the live
    // processor is present, pushes the new schedule into its shared
    // MidiSwitchState (MidiSwitchOutputProcessor::setSwitchState), which is
    // also where the triple-buffer publish actually happens. Silently
    // ignores an unknown or non-MidiSwitch node, same contract as
    // setSequencerPattern.
    void setMidiSwitchState (NodeId id, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             std::vector<MidiSwitchRotationStep> rotation,
                             std::vector<MidiSwitchInputWeight> weights);

    // AudioSwitch: setMidiSwitchState's exact analogue — updates the
    // descriptor and, if the live processor is present, pushes the new
    // schedule into it (AudioSwitchProcessor::setSwitchState). Silently
    // ignores an unknown or non-AudioSwitch node.
    void setAudioSwitchState (NodeId id, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              std::vector<AudioSwitchRotationStep> rotation,
                              std::vector<AudioSwitchInputWeight> weights);

    // CurveLfo: setPianoRollPattern's counterpart for a CurveLfo node's
    // drawn waveform — updates the descriptor and, if the live processor is
    // a CurveLfoProcessor, pushes the new points into it (CurveLfoProcessor::
    // setCurve). Silently ignores an unknown or non-CurveLfo node, or an
    // empty `points` (a curve can never have zero points to evaluate - see
    // CurveLfoProcessor::setCurve's own contract).
    void setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points);

    // Oscillator: setCurveLfoPoints' counterpart for an Oscillator node's
    // Waveform::Custom drawn shape — updates the descriptor and, if the live
    // processor is an OscillatorProcessor, pushes the points into it
    // (OscillatorProcessor::setWaveformCurve, which pre-renders them to its
    // wavetable). Silently ignores an unknown or non-Oscillator node, or an
    // empty `points`.
    void setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points);

    // Saturation: setCurveLfoPoints' counterpart for a Saturation node's
    // Custom transfer curve. Updates the descriptor and pushes the points to
    // the live SaturationProcessor (setCustomCurve). Silently ignores an
    // unknown or non-Saturation node, or fewer than 2 points.
    void setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points);

    // MidiSwitch: queues a one-off manual switch to `inputPort`, landing on
    // the next grid boundary (Manual mode's normal operation, or an
    // override on top of Rotation/Random — see MidiSwitchMode's own
    // comment). Updates the descriptor's midiSwitchQueuedInput for display/
    // persistence and, if the live processor is present, pushes the queue
    // into the shared state (MidiSwitchOutputProcessor::queueInput).
    // Silently ignores an unknown or non-MidiSwitch node.
    void queueMidiSwitchInput (NodeId id, PortId inputPort);

    // AudioSwitch: queueMidiSwitchInput's exact analogue — queues a one-off
    // manual switch to `inputPort`, landing on the next grid boundary (or
    // immediately in Trigger mode — see AudioSwitchMode's own comment).
    // Silently ignores an unknown or non-AudioSwitch node.
    void queueAudioSwitchInput (NodeId id, PortId inputPort);

    // M10 polish: records which file a Sampler node's live sample came from
    // — descriptor-only (mirrors setParamExposed's "display/metadata
    // concern" contract, not setParam()'s "the live processor cares about
    // this" one), since ProjectController pushes the actual decoded audio
    // into the live SamplerProcessor directly via getLiveProcessor() +
    // setSample() rather than through GraphModel. Silently ignores an
    // unknown or non-Sampler node, same contract as setParam().
    void setSamplerSample (NodeId id, juce::String path, juce::String fileName);

    // Drum Kit: descriptor-only, like setSamplerSample. Replaces the pad
    // list and renames every pad param and pad port to the pads' display
    // names (DrumKitLayout.h). ProjectController pushes the decoded audio
    // into the live DrumKitProcessor itself, and adds or removes pad ports
    // through setNodePorts. Ignores an unknown or non-DrumKit node.
    void setDrumKitPads (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads);

    // Resampler node design: descriptor-only update of a node's whole
    // section list plus which one is selected — same "descriptor only, the
    // live processor's decode/publish is handled separately" split as
    // setSamplerSample just above (ProjectController::setResamplerSection/
    // drainResamplerCaptures/deleteResamplerSection resolve each section's
    // samplePath and push the decoded audio into the live
    // ResamplerPlaybackProcessor directly). Silently ignores an unknown or
    // non-Resampler node, same contract as setParam().
    void setResamplerSections (NodeId id, std::vector<ResamplerSection> sections, int selectedSection);

    // PianoInput: descriptor-only update of which hardware MIDI input device
    // a Piano Input node forwards — mirrors setSamplerSample's exact "the
    // live processor is handled separately" split (ProjectController::
    // setPianoInputDevice opens the real juce::MidiInput on the live
    // PianoInputProcessor directly). Silently ignores an unknown or
    // non-PianoInput node, same contract as setParam().
    void setPianoInputDevice (NodeId id, juce::String identifier, juce::String deviceName);

    // MidiOutput: the same descriptor-only update for the hardware MIDI
    // output device a MIDI Output node sends to.
    void setMidiOutputDevice (NodeId id, juce::String identifier, juce::String deviceName);

    // AudioLoop: descriptor-only update of a node's whole track/clip
    // arrangement — same "descriptor only, live processor handled
    // separately" split as setSamplerSample just above (ProjectController::
    // setAudioLoopTracks resolves each clip's samplePath through its sample
    // cache and publishes the resolved snapshot directly to the live
    // AudioLoopProcessor). Silently ignores an unknown or non-AudioLoop
    // node, same contract as setParam().
    void setAudioLoopTracks (NodeId id, std::vector<AudioLoopTrackDescriptor> tracks, double loopLengthBeats);

    // AudioLoop: grows a freshly (re)created live processor's bus count up
    // to match its descriptor's already-loaded track count, without
    // touching the descriptor itself (unlike addAudioLoopTrack, which mints
    // a brand new port/track) — the one piece of reconciliation a live
    // processor rebuilt from scratch (undo/redo/project-load, see
    // loadInto()) needs that no other node kind does, since every other
    // node's live bus is fixed at construction regardless of descriptor
    // content (see AudioLoopProcessor.h's own "dynamic buses" DESIGN NOTE).
    // Called by ProjectController::reloadLiveAudioLoopNodes() before it
    // publishes any clip data. A no-op if the live bus count already
    // matches or exceeds the descriptor's track count, the node is unknown/
    // non-AudioLoop, or it has no live processor.
    void reconcileAudioLoopTrackBuses (NodeId id);

    // Note: descriptor-only update of an annotation node's text, modelled
    // on setGroupName's own "look up, kind-guard, assign" shape. Never
    // touches a live processor since a Note has none at all. Silently
    // ignores an unknown node or a non-Note kind.
    void setNoteText (NodeId id, juce::String text);

    // Tunnel In/Out: moves one tunnel onto `channel` and gives its single
    // port the kind `kind` (tunnelPortIdForKind's id). Cables on a port
    // that changes kind are dropped through setNodePorts' orphan cleanup.
    // Resyncs the hidden links and the modulation routes. Returns false,
    // changing nothing, for an unknown or non-tunnel node, or when the new
    // links would close a cycle with no FeedbackDelay in it. Callers keep
    // a channel's kind uniform; see ProjectController::setTunnelKind.
    bool setTunnel (NodeId id, juce::String channel, PortKind kind);

    // Would moving tunnel `id` onto `channel` (kind unchanged) close an
    // illegal audio/MIDI cycle through the tunnel links? Lets a caller that
    // moves several tunnels at once check each before changing anything.
    [[nodiscard]] bool tunnelChannelWouldCreateCycle (NodeId id, const juce::String& channel) const;

    // Note: font size (clamped to [8, 48]) and color key (stored opaquely,
    // see GraphTypes.h's own NodeDescriptor::noteColor comment), committed
    // together as one call so a color pick and the current font size never
    // land as two separate mutations. Silently ignores an unknown node or a
    // non-Note kind.
    void setNoteStyle (NodeId id, int fontSize, juce::String color);

    // Note: box width/height, each clamped to [120, 2000] - the same
    // minimums the frontend's own <NodeResizer> enforces, restated here
    // because the backend must not trust a bridge caller. Silently ignores
    // an unknown node or a non-Note kind.
    void setNoteSize (NodeId id, float width, float height);

    // Meter: box width/height, each clamped to [120, 2000] - same floor/
    // ceiling and same "backend must not trust a bridge caller" reasoning as
    // setNoteSize above. Silently ignores an unknown node or a non-Meter kind.
    void setMeterSize (NodeId id, float width, float height);

    // PianoRoll: box width/height, clamped to [240, 4000] x [190, 4000]. The
    // floor matches PianoRollNode.tsx's NodeResizer minimum, the ceiling its
    // maximum. Silently ignores an unknown node or a non-PianoRoll kind.
    void setPianoRollSize (NodeId id, float width, float height);

    // PianoRoll: the note grid's scroll offset in pixels, floored at 0. The
    // browser clamps the upper end against the live content size on restore.
    // Silently ignores an unknown node or a non-PianoRoll kind.
    void setPianoRollScroll (NodeId id, float x, float y);

    // Undo/redo's per-node delta (ProjectController::tryApplyNodeUndoDelta):
    // copies every field no live processor reads from `source` onto `id`'s
    // descriptor in one call. Name, colour, canvas and Overview positions,
    // Note text/style/size, Meter and PianoRoll box sizes and scroll. The
    // per-field setters above clamp; `source` comes from the tree those
    // setters already wrote, so it is copied as is. Silently ignores an
    // unknown node.
    void restoreDisplayState (NodeId id, const NodeDescriptor& source);

    // --- Query ---
    [[nodiscard]] bool containsNode (NodeId id) const;
    [[nodiscard]] bool containsEdge (EdgeId id) const;
    [[nodiscard]] const NodeDescriptor* getNodeDescriptor (NodeId id) const;
    [[nodiscard]] const Edge* getEdge (EdgeId id) const;

    // M5: for plugin GUI creation (AudioProcessor::createEditorIfNeeded()) and
    // parameter polling (AudioProcessor::getParameters()) — both message-
    // thread-only operations, same caller-responsibility precedent as
    // getAudioProcessorGraph(). Null for an unknown node or one with no live
    // processor (matches every other NodeKind that has no live implementation).
    // For a NodeKind::Resampler node this resolves to its CAPTURE half —
    // see getResamplerPlaybackProcessor() just below for the other half.
    [[nodiscard]] juce::AudioProcessor* getLiveProcessor (NodeId id) const noexcept;

    // Resampler node design: the PLAYBACK half of a NodeKind::Resampler
    // node's two live graph nodes — getLiveProcessor(id) above only ever
    // reaches the capture half (the node's "ordinary" toGraphNodeId), same
    // shape FeedbackDelay's own tap/capture split established (see
    // toResamplerPlaybackGraphNodeId). Null for an unknown node, a non-
    // Resampler node, or (defensively) a missing live processor.
    [[nodiscard]] juce::AudioProcessor* getResamplerPlaybackProcessor (NodeId id) const noexcept;
    [[nodiscard]] const std::unordered_map<NodeId, NodeDescriptor>& getAllNodes() const noexcept { return descriptors; }
    [[nodiscard]] const std::unordered_map<EdgeId, Edge>& getAllEdges() const noexcept { return edges; }

    // For the per-wire canvas visualizer: the level tap inserted inline on
    // every live Audio/Midi edge (see wireLiveConnection) publishes its
    // current level here. 0 for an edge with no live tap - a Control edge
    // (never live-wired, §3) or one that failed to wire for any other
    // reason - matching every other query method's "unknown id -> harmless
    // default" convention in this class rather than a special-cased error.
    [[nodiscard]] float getEdgeLevel (EdgeId id) const noexcept;

    // Same contract as getEdgeLevel just above, reading LevelTapProcessor::
    // getRmsLevel() instead of getLevel() — see that class's own doc
    // comment for how the two ballistics differ. Backs NodeKind::Meter's
    // "advanced" gauges and Output's own embedded meter (ui/src/nodes/
    // meterShared.tsx), not just the plain wire glow getEdgeLevel already
    // served.
    [[nodiscard]] float getEdgeRmsLevel (EdgeId id) const noexcept;

    // Per-channel RMS variants of getEdgeRmsLevel just above - see
    // LevelTapProcessor::getRmsLeft/getRmsRight's own doc comment. Same
    // "0 for no live tap" default. Backs the canvas Signal Field
    // background's stereo-aware rendering.
    [[nodiscard]] float getEdgeRmsLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgeRmsRight (EdgeId id) const noexcept;

    // Per-channel peak (Audio edges only) - see LevelTapProcessor::
    // getPeakLeft/getPeakRight's own doc comment. Same "0 for no live tap"
    // default as getEdgeRmsLeft/getEdgeRmsRight.
    [[nodiscard]] float getEdgePeakLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgePeakRight (EdgeId id) const noexcept;

    // 0 unless this edge's tap was constructed with truePeakEnabled=true -
    // true only for an edge feeding a NodeKind::Output node's input,
    // decided once at wireLiveConnection time. See
    // LevelTapProcessor::getTruePeakLeft/getTruePeakRight.
    [[nodiscard]] float getEdgeTruePeakLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgeTruePeakRight (EdgeId id) const noexcept;

    // Monotonic per-edge clip-block counter - see LevelTapProcessor::
    // getClipCount's own doc comment. 0 for no live tap, same convention as
    // every other getEdge* query in this class.
    [[nodiscard]] uint32_t getEdgeClipCount (EdgeId id) const noexcept;

    // Audio edges only: this edge's normalized dominant-frequency estimate
    // (spectral tilt / brightness), [0, 1] - see LevelTapProcessor::
    // getDominantTone. 0 for no live tap or a Midi/Control edge, same
    // "unknown -> harmless default" convention as getEdgeRmsLeft above.
    [[nodiscard]] float getEdgeDominantTone (EdgeId id) const noexcept;

    // Midi-mode edges only: the note number behind the live tap's current
    // getEdgeLevel() flash - see LevelTapProcessor::getLastNoteNumber's own
    // doc comment for staleness handling. -1 for no live tap or no note
    // seen yet, same convention getEdgeLevel's own comment describes.
    [[nodiscard]] int getEdgeMidiNote (EdgeId id) const noexcept;

    // Control edges only: this edge's own live modulation contribution to
    // its target, as a unitless fraction (roughly [-1, 1]/[-0.5, 0.5] for a
    // unipolar/bipolar route at full depth) rather than the target's own
    // real-world units - see ModulationRoute::contributionCell's own doc
    // comment for why, and for how this differs from the edge's static
    // amount/depth setting. 0 for an edge with no route built against it
    // yet (never wired to a param, or the param since removed), matching
    // every other query method's default convention in this class.
    [[nodiscard]] float getEdgeControlValue (EdgeId id) const noexcept;

    // Removes every node and edge (including from the live graph) and resets
    // id generation. Used by ProjectState::loadInto() to rebuild from a
    // ValueTree snapshot.
    //
    // `keepLiveNodeIds` names PluginInstance nodes whose live processor
    // survives: their descriptor and edges go like everything else's, but
    // the processor stays in the graph, prepared, with every connection
    // dropped. A later addNode() with the same id records the descriptor
    // again and restoreEdge() rewires it, so undo/redo can rebuild the
    // graph without re-instantiating plugins it did not change. Ids that
    // are not live plugin nodes are ignored.
    void clear (const std::unordered_set<NodeId>& keepLiveNodeIds = {});

    // Removes every MidiReleaseProcessor that has sent its release, or that
    // has waited over a few seconds with no audio running to send it. Message
    // thread; ProjectController::pollAllNodeState calls it every tick. See
    // MidiReleaseProcessor.h.
    void retireFinishedMidiReleases();

    // How many release nodes are still in the graph. For tests.
    [[nodiscard]] int getPendingMidiReleaseCount() const noexcept { return (int) midiReleases.size(); }

    // The graph NodeID of release node `serial`. Its own reserved bit
    // (0x02000000), apart from every edge- or node-derived id, so a rewired
    // EdgeId can never land on a release still in flight.
    static juce::AudioProcessorGraph::NodeID toMidiReleaseGraphNodeId (uint32_t serial) noexcept;

    // For LoomAudioEngine to bind to (Source/App/MainComponent.cpp) and for
    // the offline render test. Non-const: the whole point is that the caller
    // drives graph.processBlock()/prepareToPlay() on it. Everything else in
    // this class only ever mutates the graph through the methods above, so
    // this accessor doesn't widen GraphModel's own invariants — it just lets
    // one specific external owner (the audio engine) do what a graph
    // reference is for.
    [[nodiscard]] LoomProcessorGraph& getAudioProcessorGraph() noexcept { return graph; }
    [[nodiscard]] const LoomProcessorGraph& getAudioProcessorGraph() const noexcept { return graph; }

    // Parallel graph render: defers plan rebuilds until the scope closes,
    // so a burst of mutations (a project load) builds one plan, not one per
    // node and connection. Nestable.
    class LiveGraphBatch
    {
    public:
        explicit LiveGraphBatch (LoomProcessorGraph& g) noexcept;
        ~LiveGraphBatch();
        JUCE_DECLARE_NON_COPYABLE (LiveGraphBatch)
    private:
        LoomProcessorGraph& graph;
    };

    [[nodiscard]] LiveGraphBatch batchLiveGraphChanges() noexcept { return LiveGraphBatch (graph); }

    // latency-compensation pass: the graph's own rolled-up total latency
    // (juce::AudioProcessorGraph, itself a juce::AudioProcessor, calls
    // setLatencySamples() on itself from its render-sequence builder every
    // time it rebuilds — see juce_AudioProcessorGraph.cpp's
    // RenderSequenceBuilder/SequenceAndLatency — so this is always already
    // current, no polling/caching of our own needed). A const accessor
    // (unlike getAudioProcessorGraph() above, which is intentionally
    // non-const since its whole point is letting the audio engine drive
    // processBlock()/prepareToPlay()) purely for MainComponent's read-only
    // Settings-panel readout — same "both a mutable and a const accessor,
    // pick whichever fits the call site" precedent getTransportState()/
    // getModulationRouter() already establish just below.
    [[nodiscard]] int getTotalLatencySamples() const noexcept;

    // Resampler node design ("An Auto button beside Start Offset seeds the
    // value from the graph's reported latency at this node's audio input"):
    // the LONGEST audio-path latency, in samples, arriving at `id`'s audio
    // input ports — the sum of every upstream node's own
    // AudioProcessor::getLatencySamples() along the worst path, which is
    // exactly the amount a resampled chain's audio lands late by relative
    // to the bar line its capture started on.
    //
    // Deliberately NOT getTotalLatencySamples() above: that is the whole
    // graph's rolled-up figure (dominated by whatever the single most latent
    // path to the Output is), which for a Resampler tapping one branch of a
    // wide graph is routinely the wrong number entirely.
    //
    // A memoized depth-first longest-path walk that CUTS any edge leading
    // back to a node already on the current path, because this graph can
    // legally contain cycles — see GraphTypes.h's
    // nodeKindBreaksFeedbackCycle(). Cutting is what keeps a feedback loop
    // from piling the same chain's latency on top of itself and reporting a
    // multiple of the real figure.
    [[nodiscard]] int getUpstreamAudioLatencySamples (NodeId id) const;

    // Re-reads a node's latency-deciding params into its reported latency
    // (NodeKindTraits::syncLatency) and rebuilds the graph when that moved,
    // so latency compensation follows. Called by setParam on a write to a
    // param NodeKindTraits::paramAffectsLatency names. No-op for a kind
    // without the hook.
    void syncNodeLatency (NodeId id);

    // M10: the graph's tempo/position source — see TransportState's own
    // class comment. Bound to `graph` once, in the constructor
    // (graph.setPlayHead(&transport)), so every live node (native or
    // plugin) sees it via its own getPlayHead(). Non-const: ProjectController
    // calls setTempo() on it, and LoomAudioEngine calls setSampleRate()/
    // advance() every audio callback.
    [[nodiscard]] TransportState& getTransportState() noexcept { return transport; }
    [[nodiscard]] const TransportState& getTransportState() const noexcept { return transport; }

    // For LoomAudioEngine to call deliverBlock() on, once per audio
    // callback, right after graph.processBlock() — same rationale/
    // precedent as getAudioProcessorGraph()/getTransportState() just above.
    [[nodiscard]] ModulationRouter& getModulationRouter() noexcept { return router; }
    // const overload for ProjectController::pollAllNodeState()'s modulation
    // scan (a read-only poll — see ModulatedValueChange's own comment) to
    // call from a const context, same "both a mutable and a const accessor"
    // precedent getTransportState()
    // already established just above.
    [[nodiscard]] const ModulationRouter& getModulationRouter() const noexcept { return router; }

private:
    // Loom's renderer sits behind this graph's processBlock(); every
    // mutation below goes through LoomProcessorGraph's hooks, so the render
    // plan is rebuilt before each public method returns.
    //
    // DESIGN NOTE: held through a pointer so this header only forward-
    // declares LoomProcessorGraph. Including Render/LoomProcessorGraph.h
    // here put the whole render pipeline (ParallelGraphRenderer, RenderPlan,
    // AudioWorkerPool) in front of every GraphModel.h includer, about 85
    // translation units. `graph` stays a reference, so the .cpp files read
    // the same as with the old by-value member.
    std::unique_ptr<LoomProcessorGraph> graphOwner;
    LoomProcessorGraph& graph;
    TransportState transport;
    ModulationRouter router;

    std::unordered_map<NodeId, NodeDescriptor> descriptors;
    std::unordered_map<EdgeId, Edge> edges;
    EdgeId nextEdgeId = 1;

    // M-MIDI.5: the current set handed in via setMidiModulationRoutes(),
    // consulted by republishModulationRoutes() on every call alongside
    // `edges` above - see that method's own comment.
    std::vector<MidiModulationRoute> midiModulationRoutes;

    // Arrangement automation: see setAutomationRoutes.
    std::vector<AutomationRouteSpec> automationRoutes;
    std::vector<AutomationRouteSpec> releasedAutomationTargets;

    // The resolved (nodeId, paramId) -> quality-mode set that was live as of
    // the last republishModulationRoutes() call. Diffed against the freshly
    // built set every call so a target native node is told (via
    // ParameterizedNode::setParamModulated) the instant a param starts,
    // stops, or changes how it is modulated — mode 1 = Low (10 ms smoothing),
    // 2 = High (per-sample, no smoothing). Message-thread only, mirrors
    // `edges`/`midiModulationRoutes`' own "cheap hand-authored-session-sized
    // container" precedent.
    std::map<std::pair<NodeId, uint32_t>, int> modulatedParams;

    // Every node a route touched at the last republishModulationRoutes,
    // as the renderer's family keys. See refreshSubBlockFamilies.
    std::unordered_set<std::uint32_t> routeSubBlockNodes;

    // Canvas-visualizer level taps, one per currently-wired Audio/Midi edge
    // — see ensureEdgeTap/getEdgeLevel. Raw, non-owning: the graph owns the
    // actual LevelTapProcessor, same convention as every other raw pointer
    // this class hands out (getLiveProcessor).
    std::unordered_map<EdgeId, LevelTapProcessor*> edgeTaps;

    // Release nodes still in the graph, see retireFinishedMidiReleases.
    struct PendingMidiRelease
    {
        juce::AudioProcessorGraph::NodeID graphId;
        MidiReleaseProcessor* processor;   // owned by the graph
        juce::uint32 startedMs;
    };
    std::vector<PendingMidiRelease> midiReleases;
    uint32_t nextMidiReleaseSerial = 1;

    // Tunnel: the hidden In -> Out graph connections currently live, keyed
    // by (Tunnel In id, Tunnel Out id), with the kind each was wired as so
    // the right connections can be removed later. See syncTunnelLinks.
    std::map<std::pair<NodeId, NodeId>, PortKind> liveTunnelLinks;

    // Subgraph freeze: freeze source graph uid -> frozen target. Read by
    // wireLiveConnection to wire a target's outputs from its player.
    std::unordered_map<uint32_t, NodeId> freezePlayerSources;

    // Suspends id's processor and its hidden helpers (getHelperProcessors)
    // when its descriptor is frozen, resumes them otherwise. Called wherever
    // a processor is (re)created.
    void applyFrozenSuspension (NodeId id);

    // While any FeedbackDelay node exists, every render pass is capped at
    // its fixed loop length (see FeedbackDelayState). Scans descriptors;
    // called only when a FeedbackDelay comes or goes, and by clear().
    void refreshMaxPassLength();

    // Phased rendering (ParallelGraphRenderer's DESIGN NOTE): tells the
    // renderer which nodes must render once per Modulation block. Route
    // targets and sources (Control edges, MIDI Learn, automation lanes),
    // from routeSubBlockNodes, plus every FeedbackDelay, whose loop cannot
    // render longer than its own length. Called by republishModulationRoutes
    // and refreshMaxPassLength; the renderer rebuilds only on a change.
    void refreshSubBlockFamilies();

    // The renderer's family key for a graph uid: the owning NodeId for a
    // node's hidden helpers (FeedbackDelay capture, Resampler playback,
    // freeze player, MIDI Clips/ScaleFit/Splitter ports, ButtonMacro
    // buttons), the uid for a plain node, 0 for edge taps, MIDI releases
    // and the freeze capture. Decodes the packings below.
    static std::uint32_t familyOfGraphUid (std::uint32_t uid) noexcept;

    // Removes the target's player graph node and source entry, if any. No
    // rewiring: for removeNode, whose edges are going too.
    void dropFreezePlayer (NodeId target);

    // Brings the live graph's hidden tunnel connections in line with the
    // descriptors: every Audio/MIDI Tunnel In wired to every Tunnel Out of
    // the same non-empty channel and kind, nothing else. Control channels
    // never get a connection (see NodeKind::TunnelIn). Called after any
    // change that can alter a link: a tunnel added, removed or retuned.
    void syncTunnelLinks();
    void wireTunnelLink (NodeId inId, NodeId outId, PortKind kind);
    void unwireTunnelLink (NodeId inId, NodeId outId, PortKind kind);

    static juce::AudioProcessorGraph::NodeID toGraphNodeId (NodeId id) noexcept;

    // The graph NodeID of a FeedbackDelay node's hidden capture half — see
    // addLiveFeedbackDelayNode. Reserves the top bit of the id space so it
    // can never collide with toGraphNodeId's output: NodeId is a monotonic
    // counter starting at 1 (ProjectController), nowhere near 2^31.
    static juce::AudioProcessorGraph::NodeID toFeedbackDelayCaptureGraphNodeId (NodeId id) noexcept;

    // Resampler node design: the graph NodeID of a Resampler node's hidden
    // PLAYBACK half — see addLiveResamplerNode. The CAPTURE half sits at
    // the node's ordinary toGraphNodeId instead: unlike FeedbackDelay
    // (where the sink half needed the special id, since only an "In"-
    // direction port ever needs redirecting off the ordinary id — see
    // resolveLiveEndpoint), Resampler's capture half declares only the
    // single Audio In port, while playback declares BOTH Audio Out and
    // Trigger In (a Midi In) — resolveLiveEndpoint's redirect there is
    // "anything that ISN'T the one Audio In port", so it's playback, not
    // capture, that needs its own reserved id. Reserves a fifth high bit
    // (0x08000000, distinct from every other reservation on this class) so
    // it can never collide with a plain node id or any other reserved id
    // space.
    static juce::AudioProcessorGraph::NodeID toResamplerPlaybackGraphNodeId (NodeId id) noexcept;


    // The graph NodeID of the level tap inserted inline on a given edge —
    // see wireLiveConnection. Reserves a second high bit (distinct from
    // toFeedbackDelayCaptureGraphNodeId's) so it can never collide with
    // either a plain node id or a FeedbackDelay capture id: EdgeId is its
    // own monotonic counter starting at 1 (GraphModel::nextEdgeId), nowhere
    // near 2^30, and tagging it with a different bit than NodeId's own
    // reservation keeps the two id spaces (NodeId vs EdgeId) from ever being
    // confused for each other even though both start at 1.
    static juce::AudioProcessorGraph::NodeID toEdgeTapGraphNodeId (EdgeId id) noexcept;

    // MidiSwitch: the graph NodeID of one input's hidden
    // MidiSwitchInputProcessor — see addLiveMidiSwitchNode. Reserves a
    // third high bit (0x20000000, distinct from toFeedbackDelayCaptureGraphNodeId's
    // 0x80000000 and toEdgeTapGraphNodeId's 0x40000000) packed with the
    // input port's own id in the low bits, so each input's hidden node has
    // a stable, collision-free id across the node's lifetime — unlike
    // FeedbackDelay's capture half (exactly one per node, so NodeId alone
    // is enough) a MidiSwitch node can have several inputs at once, so the
    // port id has to be part of the key too.
    static juce::AudioProcessorGraph::NodeID toMidiSwitchInputGraphNodeId (NodeId id, PortId inputPortId) noexcept;

    // ScaleFit: the graph NodeID of a Key/Chord port's hidden
    // ScaleFitSideInputProcessor. Same packing as toMidiSwitchInputGraphNodeId.
    static juce::AudioProcessorGraph::NodeID toScaleFitSideInputGraphNodeId (NodeId id, PortId inputPortId) noexcept;

    // Button Macro: the graph NodeID of one button's hidden
    // ButtonMacroButtonProcessor — see addLiveButtonMacroNode. Reserves a
    // fourth high bit (0x10000000, distinct from
    // toFeedbackDelayCaptureGraphNodeId's 0x80000000, toEdgeTapGraphNodeId's
    // 0x40000000, and toMidiSwitchInputGraphNodeId's 0x20000000) packed with
    // the button's own id in the low bits — same bit-packing shape as
    // toMidiSwitchInputGraphNodeId, just 5 low bits (32 slots) rather than
    // 4, since a button id runs 1..16 and 4 bits would wrap id 16 back to 0
    // (colliding with whatever the low nibble's own zero slot means).
    static juce::AudioProcessorGraph::NodeID toButtonMacroButtonGraphNodeId (NodeId id, uint32_t buttonId) noexcept;

    void addLiveNode (const NodeDescriptor& descriptor);
    void addLiveFeedbackDelayNode (NodeId id);

    // ScaleFit: one hidden side-input node per declared Key/Chord port,
    // sharing the main processor's ScaleFitSideInputs, each with an
    // ordering connection into the main node. Called by addLiveNode once
    // the main processor is in the graph.
    void addLiveScaleFitSideInputs (const NodeDescriptor& descriptor, ScaleFitProcessor& scaleFit);

    // MIDI Splitter: one hidden MidiSplitterOutputProcessor per declared
    // MIDI Out port, sharing the main processor's MidiSplitterOutputs, each
    // fed by an eventless ordering connection from the main node so it
    // renders after it. Also sets the main processor's output count. Called
    // by addLiveNode once the main processor is in the graph, and by
    // addMidiSplitterOutput for one new port.
    void addLiveMidiSplitterOutput (NodeId id, PortId outputPortId, MidiSplitterProcessor& splitter);

    // Resampler node design: parallel to addLiveFeedbackDelayNode — see
    // Source/Nodes/ResamplerProcessor.h's own class comment for the full
    // rationale. DESIGN NOTE: deliberately adds NO ordering connection
    // between the two halves (unlike addLiveFeedbackDelayNode's tap-to-
    // capture MIDI connection) — capture and playback never exchange data
    // within a single processBlock() call (a captured section only
    // becomes playable after the message thread finalizes it), so their
    // relative render order is irrelevant. Do not "fix" that by adding one.
    void addLiveResamplerNode (NodeId id);

    // MidiSwitch: parallel to addLiveFeedbackDelayNode — constructs the
    // shared MidiSwitchState, one MidiSwitchInputProcessor per currently-
    // declared Midi-In port (each at its own toMidiSwitchInputGraphNodeId),
    // and the one MidiSwitchOutputProcessor at the node's ordinary
    // toGraphNodeId. No graph-level connections needed between them — state
    // is shared purely via the shared_ptr, not graph wiring (see
    // MidiSwitchProcessor.h's own class comment for why that's safe here,
    // unlike FeedbackDelay's tap/capture pair, which still needs a real
    // eventless MIDI connection purely for scheduler ordering).
    void addLiveMidiSwitchNode (const NodeDescriptor& descriptor);

    // Button Macro: constructs one ButtonMacroButtonProcessor per entry in
    // descriptor.buttonMacroButtons, each graph.addNode-ed at its own
    // reserved id (toButtonMacroButtonGraphNodeId) and wired to its own
    // router-owned SourceValueBlock cell (keyed by this button's Control Out
    // port, same ModulationRouter::getOrCreateSourceValueCell convention
    // Macro's own knobs use). No shared state, no ordering connections — see
    // ButtonMacroButtonProcessor.h's own class comment for why this is
    // simpler than addLiveMidiSwitchNode just above.
    void addLiveButtonMacroNode (const NodeDescriptor& descriptor);

    // MidiSwitch: shared by addMidiSwitchInput/removeMidiSwitchInput —
    // re-derives Mode/Grid from `id`'s own descriptor params (same
    // re-derivation addLiveNode's own MidiSwitch restore path already does,
    // duplicated here rather than factored out, since addLiveNode's version
    // also restores midiSwitchQueuedInput, which neither add nor remove
    // touches) and re-publishes the live MidiSwitchOutputProcessor's whole
    // schedule (mode/grid/rotation/weights/current inputPorts) from the
    // descriptor's own current state. A no-op if `id` isn't a live
    // MidiSwitch node. Needed after EITHER mutation: adding a port doesn't
    // change rotation/weights but does change which ids are valid to
    // manually queue; removing one changes all three.
    void republishMidiSwitchSchedule (NodeId id);

    // AudioSwitch: republishMidiSwitchSchedule's exact analogue, shared by
    // addAudioSwitchInput/removeAudioSwitchInput — re-derives Mode/Grid
    // from `id`'s own descriptor params and re-publishes the live
    // AudioSwitchProcessor's whole schedule from the descriptor's current
    // rotation/weights/input-port set. A no-op if `id` isn't a live
    // AudioSwitch node.
    void republishAudioSwitchSchedule (NodeId id);

    // Returns the edge's existing tap if wireLiveConnection has already
    // created one (e.g. re-wiring an edge after a plugin reload swapped its
    // endpoint's live processor — see addPluginNode/replaceLiveProcessor),
    // otherwise creates and registers a fresh one. Never destroyed except by
    // unwireLiveConnection/removeNode tearing the whole tap node down.
    LevelTapProcessor* ensureEdgeTap (EdgeId edgeId, PortKind kind, int numChannels, bool truePeakEnabled);

    // A MIDI edge is going away: adds a MidiReleaseProcessor wired straight
    // to `receiver`, fed the edge tap's held-note state, so the receiver gets
    // its Note Offs and pedal releases. Call it in the same message-thread
    // step that removes the tap. No-op for a receiver not in the graph.
    void startMidiRelease (std::shared_ptr<const MidiHeldNotes> held, juce::AudioProcessorGraph::NodeID receiver);

    // startMidiRelease for `edge` if its tap is a MIDI one with a live
    // receiver. The shared entry point for every MIDI edge teardown.
    void releaseMidiEdgeReceiver (const Edge& edge);

    // The live receiver of `edge`, after the same redirects
    // wireLiveConnection applies (FeedbackDelay capture, MidiSwitch inputs,
    // Group boundaries, ...). nullopt if it can't be resolved.
    [[nodiscard]] std::optional<juce::AudioProcessorGraph::NodeID> liveReceiverOf (const Edge& edge) const;

    // Node grouping: what wireLiveConnection actually resolves an edge
    // endpoint to — ordinarily the node itself, but see the FeedbackDelay
    // and Group cases in resolveLiveEndpoint's own comment. `direction` is
    // the direction the *edge* looks up this port under (Out for the
    // edge's fromNode, In for its toNode); the returned `direction` is the
    // *resolved* port's own declared direction, which for a Group redirect
    // is the opposite of the queried one (see GraphTypes.h's NodeKind::
    // Group comment) — audioChannelRangeForPort must be called with this
    // resolved direction, not the queried one.
    struct ResolvedEndpoint
    {
        juce::AudioProcessorGraph::NodeID graphNodeId;
        const NodeDescriptor* descriptor = nullptr;
        PortId portId = 0;
        PortDirection direction = PortDirection::Out;
    };

    [[nodiscard]] std::optional<ResolvedEndpoint> resolveLiveEndpoint (NodeId nodeId, PortId portId,
                                                                        PortDirection direction) const;

    // Node grouping + modulation: republishModulationRoutes()'s own
    // counterpart to resolveLiveEndpoint above — a Control edge never
    // becomes a real AudioProcessorGraph connection (see connect()'s DESIGN
    // NOTE), so resolveLiveEndpoint's graph-node-id-based redirect doesn't
    // apply to it; this instead chases a Control endpoint that lands on
    // either of the two things a Group node can offer a modulation edge —
    // an exposed-param mirror (a ParamDescriptor with groupExposedFromNode/
    // Param set, see setGroupParamExposed) or a Control-kind boundary port
    // mirrored from a GroupInput/GroupOutput child (see addGroupPortToTree)
    // — all the way through to the real (node, param) pair a route should
    // actually drive, or the real (node, port) pair a route should actually
    // read from. Recurses through as many levels of nesting/chaining as
    // actually exist (bounded by the graph itself, so no depth cap is
    // needed - a cycle here would require a Group to be its own ancestor,
    // which setNodeParentGroup can't produce). Returns nullopt if `nodeId`/
    // `portOrParamId` doesn't resolve to anything at all, OR if it resolves
    // to a Group boundary port/mirror with nothing wired on its OTHER side
    // yet (e.g. a boundary Control-In port with no inner edge leaving
    // GroupInput) - both are "dead end, this route delivers nowhere," which
    // republishModulationRoutes treats as "drop the route," same as any
    // other unresolvable edge.
    //
    // Two separate entry points rather than one, since a Group offers two
    // structurally different things depending on which side of an edge it's
    // on: resolveModulationTarget reads `toPort` first as an exposed-param
    // mirror's ParamDescriptor::id (the "grp"-button case), falling back to
    // a Control-In boundary PortId (the Group-Input case) if no param
    // matches; resolveModulationSource only ever reads `fromPort` as a
    // Control-Out boundary PortId, since a Group is never itself a
    // modulation SOURCE the way an exposed param can make it a target —
    // nothing publishes a source cell for the Group node itself.
    struct ResolvedModulationTarget
    {
        NodeId nodeId = invalidNodeId;
        uint32_t paramId = 0;
    };

    [[nodiscard]] std::optional<ResolvedModulationTarget> resolveModulationTarget (NodeId nodeId,
                                                                                    PortId toPort) const;

    struct ResolvedModulationSource
    {
        NodeId nodeId = invalidNodeId;
        PortId portId = 0;
    };

    [[nodiscard]] std::optional<ResolvedModulationSource> resolveModulationSource (NodeId nodeId,
                                                                                    PortId fromPort) const;

    // Control through tunnels: every real modulation source feeding the
    // Control port `fromPort` on `nodeId`. A Control Tunnel Out expands to
    // whatever feeds every Tunnel In of its channel, so fan-in sums as one
    // route per source. A Group boundary port chases its inner edge the
    // way resolveModulationSource does, recursing back here. A plain node
    // is its own source. `visiting` breaks a loop of tunnels feeding each
    // other.
    void collectModulationSources (NodeId nodeId, PortId fromPort,
                                   std::vector<ResolvedModulationSource>& out,
                                   std::vector<NodeId>& visiting) const;

    // Shared by resolveModulationTarget's Surface 1 (an edge's toPort names
    // a Group's exposed-param mirror) and setParam's own Group-redirect —
    // conceptually the same "follow groupExposedFromNode/Param" chase, but
    // keyed by a PARAM id throughout, never a port id: a mirror's own
    // ParamDescriptor::groupExposedFromParam is always the real source's
    // param id directly (see setGroupParamExposed), not something that
    // needs a further mappedControlPort lookup the way an edge's toPort
    // does. Recurses while the param found at (nodeId, paramId) is itself
    // another mirror (nested exposure); returns it unchanged once it
    // isn't. Returns nullopt only for an unknown node/param - a real,
    // non-mirror param always resolves to itself.
    [[nodiscard]] ResolvedModulationTarget resolveModulationTargetParam (NodeId nodeId, uint32_t paramId) const;

    void wireLiveConnection (const Edge& edge);
    void unwireLiveConnection (const Edge& edge);

    // Tells a KeyInputNode processor (Compressor, Gate, Saturation) whether
    // any edge in `edges` other than `ignoring` lands on its key input port.
    // A no-op for every other node. Called from wire/unwireLiveConnection,
    // addLiveNode and removeNode - see KeyInputNode's DESIGN NOTE.
    void refreshKeyInputWired (NodeId nodeId, EdgeId ignoring = invalidEdgeId);

    // Tarjan's SCC over the current edges plus one proposed (from -> to)
    // edge — true if that edge would close a cycle whose strongly-connected
    // component contains no FeedbackDelay node (§4.2). Shared by connect()
    // and restoreEdge() so the two can't drift apart, same precedent as
    // validateConnection() in GraphModel.cpp.
    [[nodiscard]] bool wouldCreateInvalidCycle (NodeId from, NodeId to, PortId toPort) const;

    // Rebuilds router's whole route table from the current edges/
    // descriptors AND midiModulationRoutes (M-MIDI.5), and republishes it —
    // called at the end of every method that can affect Control routing
    // (connect/restoreEdge/disconnect/removeNode/setControlTarget/
    // setEdgeAmount/clear/setMidiModulationRoutes). Message-thread only,
    // same as every other GraphModel mutator; cheap and infrequent (bounded
    // by ModulationSnapshot::maxRoutes), so it's simpler and more robust to
    // always rebuild fully than to track which specific routes a given call
    // actually touched.
    void republishModulationRoutes();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GraphModel)
};

} // namespace loom
