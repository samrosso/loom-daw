#pragma once

#include "../Arrangement/ArrangementFlatten.h"
#include "../Arrangement/ArrangementRecording.h"
#include "../Graph/GraphModel.h"
#include "FreezeRenderer.h"
#include "../Midi/MidiMappingManager.h"
#include "../Nodes/AudioLoopProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/NodeStateSnapshot.h"
#include "../Persistence/ProjectState.h"
#include "PresetListing.h"
#include "ProjectControllerTypes.h"
#include "ProjectTreeListeners.h"
#include "../PluginHosting/PluginGuiManager.h"
#include "../PluginHosting/PluginHost.h"
#include "../PluginHosting/PluginLoadPreparation.h"
#include "../PluginHosting/PluginScanner.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <array>
#include <atomic>
#include <map>
#include <set>

namespace loom
{

/**
    The application-level mutation API: every user-facing graph operation
    (add/remove a node, wire two ports together, drag a knob, undo) goes
    through here rather than touching GraphModel or ProjectState directly.

    This is the integration ProjectState's class comment deferred from M1.
    GraphModel and ProjectState stay independent of each other, but M2 is
    where a real caller (the native-function bridge in Source/App/Bridge)
    exists, so the calling convention documented there (validate via
    GraphModel, then mirror into ProjectState) needs one concrete, tested
    place to live rather than being reimplemented at every call site.

    Node ids are assigned here (a monotonic counter), not by the frontend,
    matching how GraphModel already assigns edge ids internally.

    From M5: also owns the plugin-specific pieces GraphModel doesn't know
    about (PluginHost for scanning/instantiating, PluginGuiManager for
    editor windows) for the same reason it owns ProjectState: GraphModel is
    the validated graph/topology cache, this is everything an "application"
    needs on top of that.

    From M6: also owns PluginScanner, which loadPlugin() consults before
    pluginHost ever touches a plugin in this process (see loadPlugin()'s
    doc comment and PluginScanner's class comment, §2.1).
*/
class ProjectController
{
public:
    ProjectController();

    // Builds a NodeDescriptor for `kind` (ports/params per §6.2's node
    // catalogue) at `position`, assigns it a new id, and applies it to both
    // GraphModel and ProjectState. `parentGroupId` (invalidNodeId = root)
    // is what makes a palette drop while the user is currently viewing
    // inside a group land as a member of it at creation time, rather than
    // always landing at the project root — see the frontend's
    // groupViewStack.
    NodeId addNode (NodeKind kind, juce::Point<float> position, NodeId parentGroupId = invalidNodeId);

    // The user-facing "drop a fresh node" path (GraphBridge::handleAddNode).
    // Identical to addNode() except that if the user has saved a preset
    // named "default" for this kind (right-click > Make Default Preset), the
    // new node is materialized from that preset instead, via the same
    // one-undo-step createNodeFromPreset() a palette preset-row drop uses,
    // so a kind can carry a project-independent starting state. Falls back
    // to a plain addNode() when there is no such preset (or it's corrupt).
    // PluginInstance is excluded here (a palette plugin drop is an empty
    // metadata node with no plugin chosen yet; its default preset, if any,
    // is applied later in finishInstantiatePlugin()). Group/GroupInput/
    // GroupOutput can't be node presets at all. `presetsRoot` defaults to
    // the real per-machine folder, overridable for tests, same hidden-state
    // hazard saveNodeAsPreset()/createNodeFromPreset() already guard.
    [[nodiscard]] NodeId addNodeWithDefaultPreset (NodeKind kind, juce::Point<float> position, NodeId parentGroupId,
                                                   double sampleRate, int blockSize,
                                                   juce::File presetsRoot = presetsRootFolder());

    // If `id` names a Group node: removes its whole contents along with it
    // (every direct member, its Group Input/Output children, and
    // recursively everything inside any nested group) as one undo step.
    // Deleting a group deletes what's in it, which is what the Delete key
    // and the context menu's Delete both mean. ungroupNode() below is the
    // path that instead promotes the members one level up and keeps them.
    // Every other node kind takes the same fast path this always has.
    void removeNode (NodeId id);

    // Blender-style dissolve (Ctrl+X): wires from/fromPort straight to
    // to/toPort, then removes `id` and every other wire it had, as ONE undo
    // step. The frontend picks the wire pair (store.ts's findDissolvePair).
    // Returns the bridging edge id, or invalidEdgeId with nothing changed if
    // the node is unknown or frozen, either end is the node itself or inside
    // it, or GraphModel refuses the bridging wire.
    EdgeId dissolveNode (NodeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort);

    // Renames any node's own display box label (NodeDescriptor::name), as
    // one undo step — the general-purpose counterpart of renameGroup/
    // renameMacroNode below, which predate this and keep their own kind
    // checks for their own call sites. Returns false for an unknown node id.
    [[nodiscard]] bool renameNode (NodeId id, juce::String name);

    // Sets/clears any node's own background accent color (NodeDescriptor::
    // nodeColor), as one undo step — the canvas context menu's "Color"
    // submenu. An empty string clears it back to the default look. Same
    // shape as renameNode above. Returns false for an unknown node id.
    [[nodiscard]] bool setNodeColor (NodeId id, juce::String color);

    // Tunnel In/Out (see GraphTypes.h's NodeKind::TunnelIn). Each is one
    // undo step and drops, in the tree too, any cable a retype orphans.
    //
    // setTunnelChannel moves this one tunnel onto `channel`, trimmed,
    // creating it if no other tunnel uses it. A channel already in use
    // keeps its kind: the moved tunnel adopts it, losing its cables if
    // that changes its kind. False for an unknown or non-tunnel node, or
    // when the move would close a cycle with no FeedbackDelay in it.
    [[nodiscard]] bool setTunnelChannel (NodeId id, juce::String channel);

    // Renames the channel `id` sits on for every tunnel on it, so links
    // survive. False for an empty name or one another channel already
    // uses (that would silently merge two channels).
    [[nodiscard]] bool renameTunnelChannel (NodeId id, juce::String newName);

    // Retypes the whole channel `id` sits on (just `id` when unlinked):
    // every tunnel on it gets a `kind` port and loses its cables.
    [[nodiscard]] bool setTunnelKind (NodeId id, PortKind kind);

    // Note: mirrors GraphModel::setNoteText into ProjectState as one undo
    // step, same shape as renameNode above. Returns false for an unknown
    // node id or a non-Note kind, so a bad bridge call is a clean false
    // rather than a silent no-op.
    [[nodiscard]] bool setNoteText (NodeId id, juce::String text);

    // Note: mirrors GraphModel::setNoteStyle (font size + color key) into
    // ProjectState as one undo step. Same false-return contract as
    // setNoteText above.
    [[nodiscard]] bool setNoteStyle (NodeId id, int fontSize, juce::String color);

    // Note: mirrors GraphModel::setNoteSize (box width/height) into
    // ProjectState as one undo step. Same false-return contract as
    // setNoteText above.
    [[nodiscard]] bool setNoteSize (NodeId id, float width, float height);

    // Meter: mirrors GraphModel::setMeterSize (box width/height) into
    // ProjectState as one undo step. Same false-return contract as
    // setNoteText above.
    [[nodiscard]] bool setMeterSize (NodeId id, float width, float height);
    // Meter: clears integrated loudness, LRA and the true-peak max on the
    // node's live MeterProcessor (a flag its next block consumes). Not
    // persisted, not undoable. False for an unknown or non-Meter node.
    bool resetMeterLoudness (NodeId id);

    // PianoRoll: mirrors GraphModel::setPianoRollSize into ProjectState as
    // one undo step. Same false-return contract as setNoteText above.
    [[nodiscard]] bool setPianoRollSize (NodeId id, float width, float height);

    // PianoRoll: mirrors GraphModel::setPianoRollScroll into ProjectState.
    // View state: no undo step, but it does mark the project dirty, so
    // autosave keeps it. Same false-return contract as setNoteText above.
    [[nodiscard]] bool setPianoRollScroll (NodeId id, float x, float y);

    // Any kind: mirrors GraphModel::setEditorView into ProjectState. Same
    // view-state contract as setPianoRollScroll just above.
    [[nodiscard]] bool setEditorView (NodeId id, const juce::String& view);

    // Returns invalidEdgeId (0) if GraphModel rejects the connection — see
    // GraphModel::connect(). Only mirrors into ProjectState on success.
    EdgeId connectEdge (NodeId from, PortId fromPort, NodeId to, PortId toPort);
    // False when the edge is unknown or locked by a freeze.
    bool disconnectEdge (EdgeId id);

    using NodeMove = loom::NodeMove;

    // "Drop node on wire": replaces `edgeId` with edge source -> nodeId:inPort
    // and nodeId:outPort -> edge target, as ONE undo step. `moves` is the drag
    // that led here, folded into that step so one Undo also puts the node
    // back where it was. Applied even if the splice is refused, so a drop on
    // a wire that can't take the node still lands where it was dropped.
    //
    // A leg the node is already wired with is reused, not connected twice.
    // nullopt, with the wiring untouched, if the edge is gone, already touches
    // nodeId, or GraphModel rejects either leg (kind mismatch, illegal cycle).
    // Otherwise returns the (input, output) leg edge ids.
    //
    // joinNodeAdd joins nodeId's addNode undo step if it is still the latest:
    // a palette drop splices right after the addNode that made the node, so
    // one Undo removes the node and restores the wire.
    std::optional<std::pair<EdgeId, EdgeId>> spliceNodeOntoEdge (NodeId nodeId, EdgeId edgeId,
                                                                 PortId inPort, PortId outPort,
                                                                 const std::vector<NodeMove>& moves,
                                                                 bool joinNodeAdd);

    // Explicit +/- input buttons pass: adds one Mixer input pair as its own
    // standalone undo step — see GraphModel::addMixerInput for what's
    // refused (an unknown/non-Mixer node, or one already at the 16-input
    // cap) and why this is an explicit user gesture rather than the old
    // automatic-on-connect one (connectEdge no longer grows a Mixer's
    // inputs as a side effect of wiring its last free one).
    [[nodiscard]] bool addMixerInput (NodeId id);

    // Explicit +/- input buttons pass: removes audio input `portId` as its
    // own standalone undo step (dropping any edge wired into it, the audio
    // edge and a Control edge into its Level's "mod" port alike, and fully
    // renumbering every surviving input after it, ids and live channel pair
    // alike). False for an unknown node/port id, or a node already at
    // MixerProcessor::minInputs (a mixer always keeps at least two inputs).
    // See GraphModel::removeMixerInput for the full mechanism and why this
    // needs a fuller renumber than MidiSwitch's removal does.
    [[nodiscard]] bool removeMixerInput (NodeId id, PortId portId);

    // Explicit "+ Add Track" button — adds one AudioLoop track as its own
    // standalone undo step. See GraphModel::addAudioLoopTrack for what's
    // refused (an unknown/non-AudioLoop node, one already at
    // AudioLoopProcessor::maxTracks, or addBus() itself refusing) and why
    // this is the first node in this codebase to grow a live bus count via
    // real AudioProcessor::addBus() rather than a fixed-width pre-allocated
    // bus. Mirrors both the new port AND the grown track/clip array into
    // ProjectState as one transaction, same shape addMixerInput uses.
    [[nodiscard]] bool addAudioLoopTrack (NodeId id);

    // Explicit "✕ Remove Track" button — removes track `trackPortId` as its
    // own standalone undo step (dropping any edge wired off it, renumbering
    // every surviving track's port id/name after it, and shrinking the live
    // bus by one). False for an unknown node/port id, or the node's last
    // remaining track. See GraphModel::removeAudioLoopTrack for the full
    // mechanism.
    [[nodiscard]] bool removeAudioLoopTrack (NodeId id, PortId trackPortId);

    // Overlay editor (AudioLoopEditor.tsx): replaces a node's whole track/
    // clip arrangement, used for every add/remove/move/trim/delete/length-
    // change edit alike, mirroring setPianoRollNotes' "always resend the
    // whole notes array" precedent. Resolves each clip's samplePath through
    // the sample cache (resolveAudioLoopSample): decoded once per unique
    // path, never evicted, the same accepted tradeoff SamplerProcessor.h's
    // DESIGN NOTE sets for a single sample, generalized to however many
    // distinct files this node's clips reference. Publishes the resolved
    // snapshot to the live AudioLoopProcessor and mirrors the (still
    // path-only) descriptor into both GraphModel and ProjectState. False
    // for an unknown/wrong-kind node or one with no live processor.
    [[nodiscard]] bool setAudioLoopTracks (NodeId id, const std::vector<AudioLoopTrackDescriptor>& tracks,
                                           double loopLengthBeats);

    // Renames audio input `portId`'s port name (e.g. "Audio In 1" ->
    // "Kick") as one undo step: the label shown in MixerNode.tsx's input
    // row, double-click-to-edit like GroupPortRow's rename. Doesn't touch
    // the paired Level/Mute params' names (still "Level N"/"Mute N"), same
    // "only the one visible label renames" scope as renameGroupPort. False
    // for an unknown node/port id or a non-Mixer node.
    [[nodiscard]] bool renameMixerInput (NodeId id, PortId portId, juce::String name);

    // Clamps via GraphModel, then mirrors the clamped value into
    // ProjectState, not the raw input. Passing the raw value through would
    // let an out-of-range input (a stale UI slider, float jitter) leave the
    // tree and the live model disagreeing about what's stored.
    void setParam (NodeId id, uint32_t paramId, float value);

    // Ctrl+click on a record-arm button (Recorder's Arm, a Mixer channel's
    // Rec N): arms it like setParam(id, paramId, 1) does, but its next take
    // starts on the next bar line rather than the first block it can (see
    // BarQuantizedStart). False, and nothing changes, for any other param.
    bool armRecordAtNextBar (NodeId id, uint32_t paramId);

    // Ctrl+click on a Mixer channel's Mute: setParam(id, paramId, muted),
    // undoable as usual, but the audible switch waits for the next bar line
    // while transport plays (MixerProcessor::quantizeNextMute). False, and
    // nothing changes, for anything but a Mixer's "Mute N".
    bool setMuteAtNextBar (NodeId id, uint32_t paramId, bool muted);

    // M10 polish: the live-audio-only half of setParam(), for a knob drag
    // that wants the parameter audible in real time on every pointer-move
    // tick without opening a new undo transaction per tick. Every
    // ProjectState mutator (setParam included) calls
    // undoManager.beginNewTransaction() on every call, which is why
    // moveNode() is documented as "once per gesture, not per frame." This
    // calls only graphModel.setParam() (clamps, updates the descriptor,
    // pushes into the live processor) and never touches projectState; the
    // caller follows up with one setParam() call on gesture-end (e.g.
    // pointer-up) for the undo-tracked commit.
    void previewParam (NodeId id, uint32_t paramId, float value);

    // M-MIDI.4: "Routing, jump mode only" - denormalizes `normalizedValue`
    // (a plain linear [0, 1] fraction of the triggering MIDI message's own
    // value range - see MidiMappingManager::handleMessage's own comment on
    // why that denormalization is deliberately NOT that class's job) into
    // (id, paramId)'s actual range and pushes it through previewParam(),
    // not setParam() - a hardware controller sweep can arrive dozens of
    // times a second (same reasoning previewParam's own doc comment gives
    // for a knob-drag gesture), so this must never open a
    // ProjectState::setParam undo transaction per MIDI message. Returns
    // the absolute value actually applied (so the caller can push a
    // param-changed event back to the frontend, which has no other way to
    // learn a hardware-driven change), or nullopt if `id`/`paramId` don't
    // resolve to anything - silently, same contract as setParam()/
    // previewParam(). Deliberately linear, not logarithmic-aware.
    //
    // M-MIDI.5: as of the yellow depth sub-knob, this is called ONLY for a
    // STEPPED (boolean/discrete) target - a CONTINUOUS target now goes
    // through updateMidiMappingSourceValue below instead, a real
    // ModulationRouter route with genuine amount/unipolar/logarithmic
    // delivery. MidiBridge's mappingTriggered callback is what decides
    // which of the two a given message's target needs, by checking the
    // target's own ParamDescriptor::stepped - see that wiring's own
    // comment. Kept unchanged (still jump-to-value, still no depth concept)
    // because a stepped param can never be a real modulation target at all
    // (GraphModel::setControlTarget's own "continuously modulating a
    // discrete choice is DSP-unstable" rule) - jump mode is not a fallback
    // here, it is the only correct behavior for this case.
    //
    // M-MIDI.9: takes the whole `mapping` now (not just its id/paramId) so
    // this can read `mapping.relative`/`mapping.takeoverMode` - the caller
    // (MainComponent) already has the full struct in hand from
    // MidiMappingManager::getMappings(), so this is a wider parameter, not
    // a new lookup. `mapping.relative == true` OR `mapping.momentary ==
    // true` always jump-applies `normalizedValue` directly, ignoring
    // takeoverMode entirely - a relative-encoder delta (already accumulated
    // into normalizedValue by MidiMappingManager before this is ever
    // called) has no absolute physical position to reconcile with the
    // target, and neither does a momentary press/release (M-MIDI.10,
    // already forced to exactly 1.0/0.0 by MidiMappingManager before this
    // is ever called either) - both ARE the absolute value, nothing for
    // pickup/scale to do. Otherwise dispatches on `mapping.takeoverMode`:
    //   jump   - unchanged M-MIDI.4 behavior, apply directly every message.
    //   pickup - compares `normalizedValue` against the target's CURRENT
    //            live fraction (read fresh from the descriptor, so an
    //            external change since the last MIDI message is picked up
    //            automatically): ignores the message until the two have
    //            crossed (opposite-signed difference between this message
    //            and the last) or landed within one MIDI step (1/127) of
    //            each other, then applies directly from then on.
    //   scale  - anchors (hardware fraction, target fraction) the first
    //            time this mode engages after a desync, then applies
    //            target = anchorTarget + (hw - anchorHw) / (edge - anchorHw)
    //            * (edge - anchorTarget), `edge` being whichever of 0/1 `hw`
    //            is moving toward - a straight line from the anchor to
    //            (0, 0) or (1, 1), so hardware and target always reach their
    //            respective extremes together with no dead zone.
    // Either mode re-anchors/un-picks-up the moment midiTakeoverState's own
    // lastAppliedFraction no longer matches the target's actual live value -
    // see midiTakeoverState's own comment for why that detection, not a
    // permanent latch, is what "something else changed it" means here.
    std::optional<float> applyMidiMappingValue (const MidiMapping& mapping, float normalizedValue);

    // M-MIDI.5: pushes `normalizedValue` (the same plain linear [0, 1]
    // fraction applyMidiMappingValue above receives) into ModulationRouter's
    // own per-mapping held-value cell, remapped to bipolar [-1, 1]
    // (2*normalizedValue - 1) first - matching every other Control source's
    // native published range (Lfo/NoiseModulator/Macro all publish [-1, 1],
    // see ModulationRoute::sourceRange's own default) so `unipolar`/
    // `logarithmic` apply through ModulationRouter::deliverBlock()'s
    // existing, completely unchanged math, no MIDI-specific special-casing
    // there at all. Message-thread call (mirrors MidiMappingManager's own
    // "arrives on the message thread" contract) - the actual audio-thread
    // delivery happens on the NEXT audio block via deliverBlock()'s own
    // per-route refresh (see ModulationRoute::midiHeldValue), inheriting
    // the same one-block latency every other Control source already has.
    // No-op if `mappingId` has no active route (e.g. its target is stepped,
    // so GraphModel::republishModulationRoutes() never built one for it) -
    // ModulationRouter::getOrCreateMidiHeldValueCell still lazily allocates
    // a cell either way (harmless: an orphaned cell with nothing reading it
    // is inert, same "cheap to leak" contract every cell in that class
    // already follows), so there is nothing to detect or guard here.
    //
    // Automation record: `targetNodeId`/`targetParamId` are the mapping's
    // own target. After storing the value, the CC counts as a hand on that
    // knob (onManualParamEdit): it detaches an attached lane while playing,
    // or latches and writes it during a record run, at the effective value
    // the router delivers. invalidNodeId skips that step.
    void updateMidiMappingSourceValue (uint32_t mappingId, float normalizedValue,
                                       NodeId targetNodeId = invalidNodeId, uint32_t targetParamId = 0);

    // M-MIDI.5: rebuilds GraphModel's whole MIDI-modulation route set from
    // `mappings` - called by MainComponent whenever MidiMappingManager
    // reports its own mapping list changed (a capture, or an amount/
    // unipolar edit - see MidiMappingManager::setMappingsChangedCallback).
    // Translates every mapping uniformly (not just ones whose target is
    // currently known to be continuous) - GraphModel::
    // republishModulationRoutes() is the single authoritative place that
    // decides whether a given target is a valid (non-stepped) modulation
    // target, so this deliberately does not duplicate that check and risk
    // the two drifting apart.
    //
    // M-MIDI.9: also the natural place to prune midiTakeoverState of any id
    // no longer present in `mappings` - this already runs every time the
    // list's SHAPE changed (capture, remove, relearn, or any commit-worthy
    // edit), the exact set of moments a mapping can disappear, so no
    // separate cleanup hook is needed.
    void syncMidiModulationRoutes (const std::vector<MidiMapping>& mappings);

    // M-MIDI.6: translates every entry in `mappings` into a
    // ProjectState::PersistedMidiMapping and wholesale-replaces the tree's
    // MidiMapping children (undo-tracked, one step). Called by
    // MainComponent only at commit-worthy moments (a capture, or an
    // amount/unipolar COMMIT) — never for a live-preview knob-drag tick,
    // matching setEdgeAmount's own commit-only persistence contract (see
    // MidiMappingManager::previewMappingAmount's own comment for why the
    // live path is kept separate).
    void persistMidiMappings (const std::vector<MidiMapping>& mappings);

    // M-MIDI.6: the inverse of persistMidiMappings — reads the tree's
    // current MidiMapping children back out, translated to real MidiMapping
    // structs. Used by MainComponent to rehydrate MidiMappingManager's
    // in-memory list (see MidiMappingManager::restoreMappings) after a
    // project load, undo, or redo, none of which MidiMappingManager itself
    // participates in.
    [[nodiscard]] std::vector<MidiMapping> loadPersistedMidiMappings() const;

    // --- Plugins (§5) ---
    using PluginLoadResult = loom::PluginLoadResult;

    // Scans and instantiates the VST3 or CLAP plugin at `path` (format
    // inferred from its extension — see PluginHost::formatNameForPath), and
    // on success adds it as a NodeKind::PluginInstance node the same way
    // addNode() does for a native kind — assigns an id, wires it into
    // GraphModel's live graph, and mirrors the descriptor into ProjectState.
    // `sampleRate`/`blockSize` come from the caller (MainComponent's
    // AudioDeviceManager) rather than being guessed here, since
    // ProjectController has no device of its own to ask.
    //
    // M6, §2.1 (extended to CLAP by M7, §7): before ever touching the plugin
    // in-process, first scans it in an isolated child process via
    // PluginScanner — see its class comment. A plugin that fails or crashes
    // that isolated scan is rejected right here (result.error set, result.id
    // left invalidNodeId) and never reaches pluginHost.loadPlugin() in this
    // process at all.
    [[nodiscard]] PluginLoadResult loadPlugin (const juce::String& path, double sampleRate, int blockSize,
                                               juce::Point<float> position);

    // Lets the isolated pre-scan above (and project reload's) trust passes
    // from earlier launches. See PluginVettingCache. PluginBridge::start()
    // wires the app's one shared cache in; tests leave it unset.
    void setPluginVettingCache (std::shared_ptr<PluginVettingCache> cache) { pluginScanner.setPersistentVetting (std::move (cache)); }

    // M9, §5.3/§8: same contract as loadPlugin() (format inferred, position
    // placed, id assigned, wired into GraphModel/ProjectState) but the
    // plugin actually runs inside its own disposable child process — see
    // SandboxedPluginNode's class comment for exactly what that buys (per-
    // node crash isolation) and what it doesn't (no remote GUI; showPluginGui
    // is a silent no-op for a node loaded this way, same "no live processor
    // has an editor" contract PluginGuiManager already gives any node kind
    // without one). Unlike loadPlugin(), doesn't pre-scan via PluginScanner
    // first — the child process itself already is the isolation boundary,
    // see SandboxedPluginNode.h's DESIGN NOTE.
    [[nodiscard]] PluginLoadResult loadPluginSandboxed (const juce::String& path, double sampleRate, int blockSize,
                                                        juce::Point<float> position);

    // §8, M10 polish: fills in a node that was already added *empty* —
    // addNode(NodeKind::PluginInstance, position) produces a metadata-only
    // node with no ports/pluginIdentifier (the palette's new "Plugin" entry
    // spawns one of these), and this is what a later "Choose Plugin..."
    // pick on that node actually loads into it. `id` must already name a
    // PluginInstance node (from addNode() above); returns an error result
    // (id left invalidNodeId, the existing empty node untouched) for an
    // unknown id or one of the wrong kind. Otherwise identical contract to
    // loadPlugin()/loadPluginSandboxed() (format inferred from `path`,
    // isolated-scan safety net for the non-sandboxed case) except the node
    // id and canvas position are the existing node's, not freshly minted.
    [[nodiscard]] PluginLoadResult instantiatePlugin (NodeId id, const juce::String& path, bool sandboxed,
                                                       double sampleRate, int blockSize);

    // The async counterpart to instantiatePlugin(), split at the point
    // prepareLoadPlugin() (PluginLoadPreparation.h) does the slow, blocking
    // child-process work — PluginBridge's handler runs that half on
    // a background thread (PluginInstantiationWorker) so the multi-second
    // cost stops freezing the WebView, then calls this on the message
    // thread with the result to do everything that actually touches
    // GraphModel/ProjectState. Re-validates `id` itself (same "unknown id
    // or wrong kind" rejection instantiatePlugin() does up front) rather
    // than trusting a check made before the background hop, since the node
    // can be deleted while the load was in flight. joinNodeAdd: a catalogue
    // drop, whose load belongs to the same undo step as the node's addNode.
    // See ProjectState::beginUndoStepOrJoinNodeAdd.
    [[nodiscard]] PluginLoadResult finishInstantiatePlugin (NodeId id, const juce::String& path, bool sandboxed,
                                                             double sampleRate, int blockSize,
                                                             PreparedPluginLoad prepared, bool joinNodeAdd = false);

    // §8 M9's "a debug 'simulate crash' command" — deliberately kills the
    // live child process behind node `id`, for testing/demonstrating the
    // isolation loadPluginSandboxed() buys. Silent no-op for an unknown
    // node or one that wasn't loaded sandboxed.
    void simulatePluginCrash (NodeId id);

    // True once node `id`'s sandboxed child process connection has been
    // confirmed lost. False for an unknown node, a non-plugin node, or an
    // in-process plugin node (nothing to report — it lives or dies with
    // this process).
    [[nodiscard]] bool hasPluginCrashed (NodeId id) const;

    // §8 M9's "a 'restart plugin' action": discards the crashed node's dead
    // child, launches a fresh one for the same plugin path, and reapplies
    // every hosted parameter's last known value (see SandboxedPluginNode::
    // getCachedParamValues/applyCachedParamValues's own comments for why
    // this — not a state-blob round trip through the now-dead child, which
    // obviously can't answer — is the actual recovery mechanism). The
    // node's id, ports, and every edge connected to it are untouched
    // throughout (GraphModel::replaceLiveProcessor). Returns false, leaving
    // the node crashed, if the reload itself fails — same "unusable, not
    // fatal" outcome every other reload path in this class already accepts.
    [[nodiscard]] bool restartPlugin (NodeId id, double sampleRate, int blockSize);

    // Toggles whether a param shows as a macro knob (§6.2's "Map parameter"
    // action, minus the Control-port branch — see the DESIGN NOTE in
    // ProjectController.cpp). Silently ignores an unknown node/param,
    // matching setParam()'s contract.
    void mapParameter (NodeId id, uint32_t paramId, bool exposed);

    // Node grouping: exposes (enabled=true) or un-exposes (enabled=false)
    // member node `id`'s param `paramId` as a mirrored knob directly on its
    // parent Group's own box — the "grp" button next to "mod" in
    // ParamKnob. Delegates validation/topology to GraphModel::
    // setGroupParamExposed, then mirrors the result into ProjectState
    // (ProjectState::addGroupExposedParam/removeGroupExposedParam).
    // Returns the affected ParamDescriptor on success (nullopt on any
    // rejection GraphModel itself logs — an unknown node/param, no valid
    // parent Group, or a redundant enable/disable).
    [[nodiscard]] std::optional<ParamDescriptor> setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled);

    // Modulation system: §6.2's "or, if the user wants it externally
    // modulatable, also creates a Control input port" — the branch
    // mapParameter() above never implemented (see its own DESIGN NOTE).
    // Delegates validation/topology to GraphModel::setControlTarget, then
    // mirrors the result into ProjectState — including, for a disable that
    // drops a wired edge, mirror-disconnecting it first (GraphModel's own
    // disable path has no route back into ProjectState — see
    // ProjectState::removeControlPort's own comment). Returns the affected
    // port on success (nullopt on any rejection GraphModel itself logs —
    // an unknown node/param, a stepped param, or a redundant enable/
    // disable).
    [[nodiscard]] std::optional<PortDescriptor> setControlTarget (NodeId id, uint32_t paramId, bool enabled);

    // Modulation system: sets a Control edge's additive depth (undo-
    // tracked). Silently ignores an unknown edge or one whose source isn't
    // a Control port, matching GraphModel::setEdgeAmount's own contract.
    void setEdgeAmount (EdgeId id, float amount);

    // Modulation system: previewParam()'s counterpart for the amount
    // knob's own drag ticks — live-audio-only, no undo transaction. The
    // caller is expected to follow up with one setEdgeAmount() call on
    // gesture-end, same previewParam()/setParam() split.
    void previewEdgeAmount (EdgeId id, float amount);

    // Modulation system: sets a Control edge's polarity (undo-tracked) —
    // see Edge::unipolar's own comment. A single discrete toggle click, not
    // a drag gesture, so unlike setEdgeAmount there's no live-preview
    // counterpart. Silently ignores an unknown edge or one whose source
    // isn't a Control port, matching GraphModel::setEdgeUnipolar's contract.
    void setEdgeUnipolar (EdgeId id, bool unipolar);

    // M11: enables/disables one of a plugin's declared secondary input buses
    // (e.g. a sidechain input) — see GraphTypes.h's PluginBusDescriptor and
    // GraphModel::setPluginBusEnabled's own comments for why this has to be
    // host-driven rather than detected from the plugin's own GUI. On
    // success, re-derives the node's ports/pluginInputBuses from the
    // now-updated live processor and mirrors both into GraphModel and
    // ProjectState (undo-tracked). Returns false for an unknown node, a
    // node with no live processor, an out-of-range busIndex, bus 0 (the
    // main bus can't be toggled), or a layout the plugin itself rejected.
    [[nodiscard]] bool setPluginBusEnabled (NodeId id, int busIndex, bool enabled);

    // --- M10 ---
    // Replaces a PianoRoll node's full pattern — see GraphModel::
    // setPianoRollPattern. Silently ignores an unknown or non-PianoRoll node.
    void setPianoRollNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Piano Roll v2 phase 4: replaces the node's CC, pitch-bend and mod
    // lanes (GraphTypes.h PianoRollLane), sanitized. Adding or removing a
    // mod lane adds or removes its Control Out port and the edges on it,
    // all in one undo step. False for an unknown or non-PianoRoll node.
    bool setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes);

    // Piano Roll v2 phase 2, see PianoRollProcessor.h's DESIGN NOTE.
    // Audition: a note on or off sent out of the node's MIDI out now,
    // transport running or not. Release drops every audition note.
    void previewPianoRollNote (NodeId id, int pitch, float velocity, bool on);
    void releasePianoRollPreviews (NodeId id);

    // Step input: the note-ons that reached the node's MIDI In since the
    // last call, and how many keys are still held.
    struct PianoRollInput
    {
        std::vector<std::pair<int, float>> notes;   // pitch, velocity 0..1
        int held = 0;
    };
    [[nodiscard]] PianoRollInput takePianoRollInputNotes (NodeId id);

    // Recording: merges the notes an armed Piano Roll captured into its
    // pattern, one undo step per node. Loop mode folds them into the
    // pattern; arrangement mode keeps their song beat. Same-pitch notes they
    // land on are replaced. Called on stop and when a node is disarmed.
    bool finalizePianoRollTakes (std::vector<NodeId>* committedNodeIds = nullptr,
                                 std::optional<NodeId> onlyNode = std::nullopt);

    // setPianoRollNotes's counterpart for a MidiRecorder node — see
    // GraphModel::setMidiRecorderPattern. Used both by the docked editor
    // (manual edits) and internally by finalizeMidiRecorderTakes() (auto-
    // commit after a take finishes recording). Silently ignores an unknown
    // or non-MidiRecorder node.
    void setMidiRecorderNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Imports a Standard MIDI File into a PianoRoll node, replacing its
    // pattern — parses via MidiFileIO::readPatternFromMidiFile then reuses
    // setPianoRollNotes for the actual GraphModel/ProjectState round trip,
    // so an import is undo-tracked exactly like a manual edit. Returns false
    // (leaving the node's existing pattern untouched) for an unknown or
    // non-PianoRoll node, or a file MidiFileIO can't read.
    [[nodiscard]] bool importPianoRollMidi (NodeId id, const juce::File& file);

    // The Files tab's drop of a MIDI file: one new Piano Roll holding that
    // file's notes, named after it, ONE undo step. Atomic rather than the
    // add-then-load two-step a sample drop uses, so a file that won't parse
    // never leaves an empty node behind. invalidNodeId if it won't.
    [[nodiscard]] NodeId createPianoRollFromMidi (const juce::File& file, juce::Point<float> position,
                                                  NodeId parentGroupId);

    // Exports a PianoRoll node's current pattern to a Standard MIDI File —
    // see MidiFileIO::writePatternToMidiFile. Returns false for an unknown
    // or non-PianoRoll node, or a file that couldn't be written.
    [[nodiscard]] bool exportPianoRollMidi (NodeId id, const juce::File& file) const;

    // Replaces a Sequencer node's full step pattern — see GraphModel::
    // setSequencerPattern. Silently ignores an unknown or non-Sequencer
    // node. Clamps every note's pitch to fixedPitch +/- 36 semitones (the
    // step's own pitch offset) before it reaches GraphModel/ProjectState —
    // see this method's own .cpp comment.
    void setSequencerSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Changes a Sequencer node's Rate (grid subdivision, see
    // SequencerProcessor::rateParamId) to `newDivisionIndex`, rescaling the
    // node's own current pattern (read fresh from its descriptor, not passed
    // by the caller, to avoid racing an in-flight step edit) by
    // newStepBeats/oldStepBeats so the same steps stay on/off and every
    // step's Decay fraction is preserved; only the loop's total real-time
    // duration changes. See this method's .cpp comment for the full
    // rationale. Commits the param change and the rescaled pattern as ONE
    // undo transaction; silently ignores an unknown/non-Sequencer node or an
    // out-of-range index.
    void setSequencerRate (NodeId id, int newDivisionIndex);

    // MidiSwitch: replaces a switcher's mode/grid/rotation/weights as one
    // gesture — see GraphModel::setMidiSwitchState. Silently ignores an
    // unknown or non-MidiSwitch node, same contract as setSequencerSteps.
    void setMidiSwitchState (NodeId id, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             std::vector<MidiSwitchRotationStep> rotation,
                             std::vector<MidiSwitchInputWeight> weights);

    // CurveLfo: replaces a curve LFO's full drawn waveform, see
    // GraphModel::setCurveLfoPoints. Silently ignores an unknown or
    // non-CurveLfo node, or an empty `points` (a curve can never have zero
    // points to evaluate). Sorts `points` ascending by x before it reaches
    // GraphModel/ProjectState regardless of what the caller sent,
    // belt-and-suspenders on top of the frontend editor's own
    // sorted-by-construction dragging (matching setSequencerSteps'
    // pitch-forcing precedent), since CurveLfoProcessor::evaluateCurve's
    // segment search assumes ascending x.
    void setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points);

    // Oscillator: replaces an Oscillator node's Waveform::Custom drawn shape
    // — see GraphModel::setOscillatorWaveform. Same "silently ignore an
    // unknown or wrong-kind node or an empty list, sort ascending by x and
    // clamp x/y/curve into range before it reaches GraphModel/ProjectState"
    // contract as setCurveLfoPoints above (the two share CurveLfoPoint and
    // its evaluateCurve() segment search, which assumes ascending x).
    void setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points);

    // Saturation: replaces the Custom mode's drawn transfer curve, see
    // GraphModel::setSaturationCurve. One undo transaction per call. Refuses
    // (returns false) an unknown or non-Saturation node and fewer than 2 or
    // more than CurveLfoProcessor::maxPoints points. Clamps y to [-1, 1] and
    // tension to [-1, 1], sorts by x, then pins the first point to x = 0
    // and the last to x = 1: the curve spans the whole shaper input range
    // and never wraps.
    bool setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points);

    // Saturation: Mode A's own shape at its current Shape A, `count` evenly
    // spaced samples of shaper input -1..+1 (SaturationProcessor::
    // sampleModeA). Backs the curve editor's "Copy Mode A", so the frontend
    // never re-implements a shaper. Empty for an unknown/non-Saturation node
    // or one with no live processor.
    [[nodiscard]] std::vector<float> getSaturationModeACurve (NodeId id, int count) const;

    // MidiSwitch: queues a one-off manual switch to `inputPort`, landing on
    // the next grid boundary regardless of Rotation/Random, see
    // GraphModel::queueMidiSwitchInput. Live-audio-only, no undo transaction
    // (mirrors previewParam's "the caller decides what's a gesture"
    // contract): the queue is transient scheduling state, not authored
    // project content, so there's nothing to persist or undo here.
    void queueMidiSwitchInput (NodeId id, PortId inputPort);

    // MidiSwitch: adds one Midi-In input as its own standalone undo step —
    // see GraphModel::addMidiSwitchInput for what's refused (an unknown/
    // non-MidiSwitch node, or one already at the 8-input cap) and why this
    // is an explicit user gesture rather than an automatic-on-connect one.
    [[nodiscard]] bool addMidiSwitchInput (NodeId id);

    // MidiSwitch: removes Midi-In input `portId` (dropping any edge wired
    // into it, and pruning any Rotation step/Random weight entry that
    // referenced it) as its own standalone undo step. False for an unknown
    // node/port id, or a node already at MidiSwitchState::minInputs (a
    // switcher always keeps at least two inputs) — see GraphModel::
    // removeMidiSwitchInput.
    [[nodiscard]] bool removeMidiSwitchInput (NodeId id, PortId portId);

    // AudioSwitch: setMidiSwitchState's exact analogue — see GraphModel::
    // setAudioSwitchState. Silently ignores an unknown or non-AudioSwitch
    // node, same contract as setSequencerSteps.
    void setAudioSwitchState (NodeId id, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              std::vector<AudioSwitchRotationStep> rotation,
                              std::vector<AudioSwitchInputWeight> weights);

    // AudioSwitch: queueMidiSwitchInput's exact analogue — see GraphModel::
    // queueAudioSwitchInput. Same live-audio-only, no-undo-transaction
    // contract.
    void queueAudioSwitchInput (NodeId id, PortId inputPort);

    // AudioSwitch: addMidiSwitchInput's exact analogue — see GraphModel::
    // addAudioSwitchInput for what's refused (an unknown/non-AudioSwitch
    // node, or one already at the 8-input cap).
    [[nodiscard]] bool addAudioSwitchInput (NodeId id);

    // AudioSwitch: removeMidiSwitchInput's exact analogue — see
    // GraphModel::removeAudioSwitchInput for what's refused (an unknown
    // node/port id, or a node already at AudioSwitchProcessor::minInputs).
    [[nodiscard]] bool removeAudioSwitchInput (NodeId id, PortId portId);

    // MIDI/Audio Clips: renames one switchable input ("Couplet", "Refrain").
    // The name is the port's own name, so the rotation picker, arrangement
    // lane and MIDI panel all show it. An empty (or all-space) name restores
    // the default positional "MIDI In N"/"Audio In N". Undoable, one
    // transaction. Refuses an unknown node, a non-switch node, or a port that
    // is not a switchable input (Trigger In, the output).
    [[nodiscard]] bool renameSwitchInput (NodeId id, PortId portId, juce::String name);

    // Clamps to a sane musical range and pushes into both the live
    // TransportState (every node's getPlayHead() sees it on the next block)
    // and ProjectState (persisted, undoable, same contract as setParam()).
    void setTempo (double bpm);
    [[nodiscard]] double getTempo() const;

    // Transport play/stop, straight through to TransportState. See that
    // class's comment for the two-button (not play/pause) semantics.
    // Deliberately not mirrored into ProjectState/persisted: session/runtime
    // state, not authored project content, so a reloaded project always
    // comes back playing (the "runs continuously" default) regardless of
    // whether it was stopped when saved.
    void play();
    // Returns true when stopping changed node descriptors or the
    // arrangement (a MidiRecorder take committed, a Resampler capture became
    // a section, an automation/switch take was written). The frontend does a
    // full graph refetch only then: on a large graph that refetch is what
    // froze the UI on every transport click. `changedNodeIds`, when given,
    // receives every node whose descriptor stopping changed (MidiRecorder
    // takes, Resampler sections), so the bridge can patch just those.
    bool stop (std::vector<NodeId>* changedNodeIds = nullptr);

    // Pause/resume (Ctrl+Space). pause() is stop() that parks the play head
    // where it stopped instead of at bar 1; same return and out parameter.
    // resume() plays from where the last Stop or pause left the song. A
    // ruler seek since, a second Stop, a load or New Project forget that
    // spot, and resume() is a plain play() then.
    bool pause (std::vector<NodeId>* changedNodeIds = nullptr);
    void resume();
    [[nodiscard]] bool isPlaying() const;

    // Arrangement panel: the audio thread already stopped the transport at
    // the song end (TransportState::handleBoundaryAfterAdvance). This runs
    // the message-thread half of stop() that the audio thread can't:
    // finalizing takes, and reattaching every arrangement lane. Called by
    // MainComponent's 30Hz tick once TransportState::consumeAutoStopped()
    // reports it.
    void handleTransportAutoStopped();

    // Song export: SongExporter borrows the transport's song end and loop
    // region for its offline run (range end, loop off). This puts the
    // arrangement's own back once the export finishes.
    // Export always renders the arrangement, automation and clip switching
    // included, even with the Live switch on. beginSongExportArrangement()
    // plays it for the export without touching the saved Live state, before
    // the device is detached; restoreTransportSongRegion() hands Live back.
    void beginSongExportArrangement();
    void restoreTransportSongRegion();

    // --- Subgraph freeze ----------------------------------------------------
    //
    // Freezing renders a target node, plus everything upstream that feeds
    // only it (GraphModel::computeFreezeSet), offline into a loop file. A
    // hidden player then stands in for the target's outputs and every
    // member's processor is suspended, so the set costs no CPU. Members are
    // locked: params, wires, deletes and grouping are refused until the set
    // is unfrozen. Unfreezing is instant, since the suspended processors
    // never went away. Both are one undo step; the file stays on disk.
    //
    // The render itself needs the audio device detached, so it runs in
    // three steps driven by FreezeBridge: planFreeze, a FreezeRenderer run,
    // then commitFreeze.

    using FreezePlan = loom::FreezePlan;

    // Checks the target and works out the set, the beat range and a fresh
    // file name. nullopt with `error` set when it cannot be frozen.
    [[nodiscard]] std::optional<FreezePlan> planFreeze (NodeId target, int startBar, int bars, juce::String& error) const;

    // Applies a finished render as one undo step. False with `error` when
    // the graph changed under the render or the file cannot be read.
    bool commitFreeze (const FreezePlan& plan, juce::String& error);

    // Unfreezes the set `target` heads, as one undo step. False when
    // `target` is not a freeze target.
    bool unfreezeNode (NodeId target);

    [[nodiscard]] bool isNodeFrozen (NodeId id) const;

    static constexpr int maxFreezeBars = 256;

    // The renderer FreezeBridge drives between planFreeze and commitFreeze.
    // Owned here because it adds and removes its capture node on the graph.
    [[nodiscard]] FreezeRenderer& getFreezeRenderer() noexcept { return freezeRenderer; }

    // M10 polish: reads `file` via sampleFormatManager, hands the decoded
    // audio to `id`'s live SamplerProcessor (getLiveProcessor() +
    // dynamic_cast, same precedent as setPianoRollPattern's), and mirrors
    // the file path/name into both GraphModel's descriptor
    // (GraphModel::setSamplerSample) and ProjectState. Not undo-tracked
    // (ProjectState::replaceNode opens its own transaction, same
    // "this is a load, not a live-edit gesture" reasoning as
    // instantiatePlugin's mirror). Returns false (and logs) for an
    // unknown/wrong-kind node, a file that doesn't exist, or one no
    // registered juce::AudioFormat can read. joinNodeAdd: same as
    // finishInstantiatePlugin's, for a sample dragged in from the catalogue.
    [[nodiscard]] bool loadSample (NodeId id, const juce::File& file, bool joinNodeAdd = false);

    // loadSample() without its tree write: decodes into the live processor
    // and updates GraphModel only, for a caller that mirrors the node into
    // ProjectState itself as part of a larger undo step.
    [[nodiscard]] bool loadSampleLive (NodeId id, const juce::File& file);

    [[nodiscard]] const juce::String& getLastSampleError() const noexcept { return lastSampleError; }

    // --- Drum Kit (ProjectControllerDrumKit.cpp) ------------------------------
    // Every edit is one undo step and returns false on refusal: an unknown
    // or non-DrumKit node, a pad outside 0..15, an unreadable file.

    // Loads `file` onto `pad`. The pad's custom name is dropped, so its name
    // follows the new file.
    [[nodiscard]] bool loadDrumPadSample (NodeId id, int pad, const juce::File& file);

    // The first file lands on `pad`, the rest fill the next empty pads
    // upward, no wrap. Files with no pad left, or that can't be read, are
    // counted in `skipped`. False when nothing loaded.
    using DrumPadLoadResult = loom::DrumPadLoadResult;
    [[nodiscard]] DrumPadLoadResult loadDrumPadSamples (NodeId id, int pad, const juce::Array<juce::File>& files);

    // Clears the pad's file and name, keeps its params, and takes it off
    // Port (removing the port and its edges) when it was on one.
    [[nodiscard]] bool clearDrumPad (NodeId id, int pad);

    // Renames the pad, its 13 params and its port together. Automation,
    // MIDI mappings and control targets key on param id, so they follow.
    // An empty name restores the file-derived one.
    [[nodiscard]] bool renameDrumPad (NodeId id, int pad, juce::String name);

    // Reverse: hands the pad the reversed (or forward) decoded buffer from
    // the sample cache, AudioLoopClipDescriptor::reversed's precedent.
    [[nodiscard]] bool setDrumPadReverse (NodeId id, int pad, bool reversed);

    // Output: true sends the pad to its own port 100 + pad, false back to
    // the main mix, removing the port and unwiring its edges.
    [[nodiscard]] bool setDrumPadOutput (NodeId id, int pad, bool toPort);

    // Plays (or releases) a pad through the live node. Not an edit: no undo
    // step, not part of the project.
    [[nodiscard]] bool auditionDrumPad (NodeId id, int pad, float velocity, bool noteOn);

    // --- Drum Pattern ---------------------------------------------------------

    // Replaces a Drum Pattern's hits. Refused (false, nothing changes) when
    // a hit's pitch is outside 36..51, its start is off the current Rate's
    // step grid or past the pattern, or two hits share a lane and step.
    // Each hit's length is normalised to one step. One undo step.
    [[nodiscard]] bool setDrumPatternSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // setSequencerRate's twin: Rate change plus the rescaled hits, one undo
    // step. False for an unknown node or an unchanged rate.
    bool setDrumPatternRate (NodeId id, int newDivisionIndex);

    // PianoInput: picks the hardware MIDI input device node `id` forwards.
    // `identifier` is a juce::MidiDeviceInfo::identifier (one of
    // MidiBridge::handleGetMidiDeviceOptions()'s values), or "" for None. Opens
    // the device on the live PianoInputProcessor (getLiveProcessor() +
    // dynamic_cast, same precedent as loadSample above), then mirrors
    // midiInputDeviceId/Name into GraphModel's descriptor and ProjectState
    // (undo-tracked, one step, same shape as loadSample's mirror). Rejects
    // (ok=false) an unknown id, a non-PianoInput node, one with no live
    // processor, or (only when `identifier` is non-empty) a device that
    // won't open, leaving the descriptor untouched. Deliberately independent
    // of Settings > MIDI / MidiControllerHub, see NodeKind::PianoInput's
    // comment.
    using PianoInputDeviceResult = loom::PianoInputDeviceResult;
    [[nodiscard]] PianoInputDeviceResult setPianoInputDevice (NodeId id, const juce::String& identifier);

    // PianoInput hot-plug: re-applies every PianoInput node's persisted
    // midiInputDeviceId to its live processor. setDevice() is idempotent
    // when the id is already open and closes the live input when the id
    // vanishes from juce::MidiInput::getAvailableDevices() while keeping the
    // desired id, so this one pass covers both unplug (id gone -> close) and
    // replug (id back -> reopen). No descriptor/ProjectState mutation: a
    // hot-plug isn't a user edit. Called from MidiBridge's
    // MidiControllerHub device-state callback (the same place the
    // midi-device-update push event fires from).
    void refreshPianoInputDevices();

    // MidiOutput: picks the hardware MIDI output device node `id` sends to.
    // Same contract as setPianoInputDevice above, against
    // juce::MidiOutput::getAvailableDevices(), except that the open runs in
    // the background (MidiOutputProcessor's "opening off the message thread"
    // DESIGN NOTE) and `done` reports later, on the message thread, exactly
    // once. `superseded`: a newer pick or the node's removal came first, and
    // that later call owns the outcome.
    using MidiOutputDeviceResult = loom::MidiOutputDeviceResult;
    void setMidiOutputDevice (NodeId id, const juce::String& identifier,
                              std::function<void (MidiOutputDeviceResult)> done);

    // MidiOutput hot-plug, the refreshPianoInputDevices() counterpart, called
    // from the same MidiBridge callback. Closes a node's device when it
    // leaves the OS list and reopens it when it returns (MidiOutputProcessor::
    // refreshDevice). No descriptor/ProjectState mutation.
    void refreshMidiOutputDevices();

    // Zoom-aware windowed waveform peaks (AudioLoop editor Tier 1 §3),
    // replacing the old fixed-256-bucket getSampleWaveform()/
    // getSampleWaveformForPath() pair (both deleted). Used by
    // AudioLoopNode.tsx/AudioLoopEditor.tsx's per-clip/per-track waveforms
    // (keyed by an arbitrary file path, since a clip references its own
    // source file) and by SamplerNode.tsx's visualizer, which calls this
    // with startSeconds == 0, endSeconds == 0 (whole file) and
    // buckets == 256 to stay pixel-identical to the old call. See §3.4's
    // bit-identical bucketing requirement and bucketWaveformPeaks()'s
    // comment in the .cpp.
    //
    // `endSeconds <= 0` means "to the end of the file." `buckets` is
    // clamped to [16, 4096]. The window is clamped to the file's real
    // bounds, and the clamped result is echoed back in
    // `windowStartSeconds`/`windowEndSeconds` so a caller can map bucket
    // index back to real time without re-deriving the clamp. `ok` is false
    // for an empty path or a file that can no longer be decoded, same
    // failure contract the deleted calls had.
    //
    // Served from `audioLoopSampleCache` with no disk read when `path` is
    // already resolved there (every clip an AudioLoop node renders already
    // paid that decode cost, see resolveAudioLoopSample()); otherwise reads
    // only the requested span from a fresh juce::AudioFormatReader into a
    // scratch buffer discarded at the end of the call. Either branch, this
    // must never INSERT into audioLoopSampleCache: that cache is pointed at
    // by live snapshot slots the audio thread reads, and only clip
    // resolution (resolveAudioLoopSample(), from setAudioLoopTracks()) is
    // allowed to grow it (§3.3). Not const: AudioFormatManager::
    // createReaderFor isn't const either.
    using SampleWaveformWindow = loom::SampleWaveformWindow;
    [[nodiscard]] SampleWaveformWindow getSampleWaveformWindow (const juce::String& path, double startSeconds,
                                                                 double endSeconds, int buckets);

    // Test-only accessor (ProjectControllerTests.cpp): does
    // audioLoopSampleCache already hold a decode for `path`? Lets a test
    // observe getSampleWaveformWindow()'s "never inserts into the cache for
    // an unresolved path" contract without exposing the cache map itself.
    // Not called from production code.
    [[nodiscard]] bool isAudioLoopPathCached (const juce::String& path) const;

    // Test-only accessor, same shape: does sampleDecodeCache hold `path`'s
    // decode, and how many decodes has it run since construction?
    [[nodiscard]] bool isSamplePathDecodeCached (const juce::String& path) const;
    [[nodiscard]] int getSampleDecodeCount() const noexcept { return sampleDecodeCount; }

    // For LoomAudioEngine to bind to (Source/App/MainComponent.cpp) — same
    // rationale/precedent as getAudioProcessorGraph() just below.
    [[nodiscard]] TransportState& getTransportState() noexcept { return graphModel.getTransportState(); }

    // For LoomAudioEngine to call deliverBlock() on every audio callback —
    // same rationale/precedent as getTransportState()/getAudioProcessorGraph().
    [[nodiscard]] ModulationRouter& getModulationRouter() noexcept { return graphModel.getModulationRouter(); }

    // Opens/reuses or hides the plugin's real native GUI window. Both are
    // silent no-ops for an unknown node or one with no live processor/
    // editor. The frontend should not infer Edit-button state from these
    // return values — see setPluginGuiStateCallback().
    bool showPluginGui (NodeId id);
    void hidePluginGui (NodeId id);

    // Fires whenever a plugin editor's visibility changes for any reason —
    // opened, hidden via hidePluginGui(), or closed by the user from the
    // window's own titlebar (§5.2: "closing the plugin's window from its own
    // titlebar correctly reverts the Edit button"). MainComponent wires this
    // once to push a "plugin-gui-state" event to the frontend (§6.1).
    void setPluginGuiStateCallback (std::function<void (NodeId, bool)> cb);

    using ParamChange = loom::ParamChange;

    // Polls every PluginInstance node's exposed params for a value that no
    // longer matches what GraphModel last recorded, the only way to learn
    // about a change the plugin's own GUI made (or automation), since
    // AudioProcessorParameter has no host-facing change notification to
    // subscribe to. Every genuine change found is mirrored into
    // GraphModel/ProjectState like setParam() (clamped, one undo step) and
    // returned so PluginBridge can push "param-changed" events. Bounded by
    // exposed-param count, not total plugin param count, so this stays cheap
    // even for plugins with hundreds of parameters. MainComponent's
    // tick no longer calls this directly: it gets the identical
    // result from pollAllNodeState().pluginParamChanges, one slice of the
    // consolidated getAllNodes() traversal below. This method survives only
    // as a thin wrapper around that call, because
    // PluginHostingTests.cpp/ClapHostingTests.cpp call it directly — a
    // genuine external caller found while consolidating the twelve
    // per-node-kind timer polls into pollAllNodeState() (see its own
    // comment for what the plugin-param scan itself does).
    [[nodiscard]] std::vector<ParamChange> syncPluginParams();

    // M9, §5.3/§8/§6.1: the "plugin-crashed" event's polling source. Needs
    // the same "poll, diff against what the frontend last knew, return only
    // what changed" shape as syncPluginParams(), for the same reason: a
    // sandboxed node's crashed state can flip on its own
    // (handleConnectionLost(), on a background thread, some time after
    // simulatePluginCrash() sends the message) with no other route back to
    // the message thread. Only ever reports on nodes loaded via
    // loadPluginSandboxed() (an in-process plugin node has nothing to
    // report, see hasPluginCrashed). Called from the same ~30Hz timer as
    // syncPluginParams().
    using CrashStateChange = loom::CrashStateChange;
    [[nodiscard]] std::vector<CrashStateChange> syncPluginCrashState();

    // Canvas-visualizer level meters (§6.1's "meter-update"). Unlike
    // syncPluginParams/syncPluginCrashState above, this doesn't diff against
    // a last-known value: a level is cheap to report every tick, and levels
    // change on essentially every poll anyway (continuous decay), so
    // diffing would buy nothing. Every edge is reported, including one with
    // no live tap (GraphModel::getEdgeLevel returns 0 for those): simpler
    // for MainComponent to serialize a uniform list than to track which
    // edges are "meterable". Called from the same ~30Hz timer as the
    // others.
    // `rms` (for NodeKind::Meter/Output's advanced gauges, see
    // GraphModel::getEdgeRmsLevel) follows the same "every edge, 0 if no
    // live tap" contract as `level`.
    // `rmsLeft`/`rmsRight` (per-channel), `note` (Midi edges only, -1 if
    // none), `controlValue` (Control edges only, 0 if none), and
    // `dominantTone` (Audio edges only, a normalized log-scale spectral
    // tilt / brightness estimate, 0 if none) all follow the same
    // "every edge, harmless default if not applicable" contract, feeding
    // the canvas Signal Field background's richer per-kind rendering.
    using EdgeMeterLevel = loom::EdgeMeterLevel;
    [[nodiscard]] std::vector<EdgeMeterLevel> pollEdgeMeters() const;

    using ModulatedValueChange = loom::ModulatedValueChange;

    using LfoPhaseChange = loom::LfoPhaseChange;

    using EnvelopePhaseChange = loom::EnvelopePhaseChange;

    using CurveLfoPhaseChange = loom::CurveLfoPhaseChange;

    using NoiseScopeChange = loom::NoiseScopeChange;

    using CompressorGainReductionChange = loom::CompressorGainReductionChange;

    using FilterSpectrumChange = loom::FilterSpectrumChange;

    using ParametricEqSpectrumChange = loom::ParametricEqSpectrumChange;

    using VocoderBandChange = loom::VocoderBandChange;

    using ArpeggiatorChange = loom::ArpeggiatorChange;

    using GranularChange = loom::GranularChange;

    using PitchTrackerChange = loom::PitchTrackerChange;

    using MeterNodeChange = loom::MeterNodeChange;

    using SaturationStateChange = loom::SaturationStateChange;

    using SaturationCurveChange = loom::SaturationCurveChange;

    using RecorderState = loom::RecorderState;

    using HardwareInputState = loom::HardwareInputState;

    using MixerRecordState = loom::MixerRecordState;

    // Recorder live waveform (RecorderNode.tsx's in-progress waveform
    // panel): pull-based, not pushed at 30Hz like RecorderState above. The
    // bulk float peak data stays off the fixed-rate push channel, same
    // "fetch on demand" rationale as getSampleWaveformWindow(). `sinceCount`
    // lets the caller fetch only buckets it doesn't already have (pass 0 for
    // everything); `ok` is false for an unknown/wrong-kind node or one with
    // no live processor. See RecorderProcessor::getWaveformSince's comment.
    using RecorderWaveformDelta = loom::RecorderWaveformDelta;
    [[nodiscard]] RecorderWaveformDelta getRecorderWaveform (NodeId id, int sinceCount) const;

    // Recorder take history (RecorderNode.tsx's export panel): pull-based,
    // changes only on a successful stop/finalize — same "fetch on demand"
    // rationale as getRecorderWaveform() above. Deliberately carries no file
    // path — see exportRecorderTake()'s own comment for why export always
    // resolves (nodeId, takeIndex) natively instead. See RecorderProcessor::
    // getTakeHistory's own "take history" DESIGN NOTE for why this is
    // in-memory/session-only, not persisted.
    using RecorderTake = loom::RecorderTake;
    [[nodiscard]] std::vector<RecorderTake> getRecorderTakeHistory (NodeId id) const;

    [[nodiscard]] const juce::String& getLastRecorderExportError() const noexcept { return lastRecorderExportError; }

    // Copies take `takeIndex` (0 = oldest, into that node's own take
    // history — see getRecorderTakeHistory()) to `destination` verbatim (no
    // re-encode). Resolves the source file through the node's OWN tracked
    // history rather than accepting a raw path from the frontend, so this
    // call can only ever touch a file this node's own recording actually
    // produced. False (+ getLastRecorderExportError() explains why) for an
    // unknown/wrong-kind node, an out-of-range takeIndex, a take file no
    // longer on disk, or a failed copy. See MainComponent::
    // handleExportRecorderTake for the FileChooser half of this flow.
    bool exportRecorderTake (NodeId id, int takeIndex, const juce::File& destination);

    using MidiRecorderState = loom::MidiRecorderState;

    // MidiRecorder take history (MidiRecorderNode.tsx's take list): pull-
    // based, same "fetch on demand, changes only on a successful
    // stop/finalize" rationale as getRecorderTakeHistory(). Carries no notes
    // array so history stays lightweight; a take's actual notes are only
    // sent when exported to a new PianoRoll (createPianoRollFromMidiRecorderTake below)
    // or is exported. See MidiRecorderProcessor::getTakeHistory's
    // "take history" DESIGN NOTE for why this is in-memory/session-only.
    using MidiRecorderTake = loom::MidiRecorderTake;
    [[nodiscard]] std::vector<MidiRecorderTake> getMidiRecorderTakeHistory (NodeId id) const;

    // Creates a new PianoRoll node holding take `takeIndex`'s notes (0 =
    // oldest, into that node's take history), placed beside the recorder in
    // its own group, named "Take N". One undo step, the same atomic shape
    // createPianoRollFromMidi uses. The recorder's own pattern is left
    // untouched. invalidNodeId for an unknown/wrong-kind node or an
    // out-of-range takeIndex.
    [[nodiscard]] NodeId createPianoRollFromMidiRecorderTake (NodeId id, int takeIndex);

    [[nodiscard]] const juce::String& getLastMidiRecorderExportError() const noexcept { return lastMidiRecorderExportError; }

    // Writes take `takeIndex`'s notes to `destination` as a Standard MIDI
    // File via MidiFileIO::writePatternToMidiFile, the same codec
    // importPianoRollMidi/exportPianoRollMidi use. False (with
    // getLastMidiRecorderExportError() explaining why) for an
    // unknown/wrong-kind node, an out-of-range takeIndex, or a write
    // failure. See RecordingBridge::handleExportMidiRecorderTake for the
    // FileChooser half of this flow.
    bool exportMidiRecorderTake (NodeId id, int takeIndex, const juce::File& destination);

    // Resampler live waveform (ResamplerNode.tsx's in-progress waveform
    // strip): pull-based, not pushed at 30Hz, same "fetch on demand, bulk
    // float data stays off the fixed-rate push channel" rationale as
    // getRecorderWaveform(). See ResamplerCaptureProcessor::
    // getWaveformSince's comment.
    using ResamplerWaveformDelta = loom::ResamplerWaveformDelta;
    [[nodiscard]] ResamplerWaveformDelta getResamplerWaveform (NodeId id, int sinceCount) const;

    // Resampler node design: selects section `index` (into the node's
    // resamplerSections list) as the currently playable one. Decodes it
    // from disk (see decodeAndPublishResamplerSection()), publishes it to
    // the live ResamplerPlaybackProcessor, updates resamplerSelectedSection,
    // and persists (ProjectState::setResamplerSections). False for an
    // unknown/wrong-kind node, an out-of-range index, or a file that can no
    // longer be decoded.
    [[nodiscard]] bool setResamplerSection (NodeId id, int index);

    // Resampler node design: the STORED section at `index`, downsampled to
    // `buckets` min/max peak pairs, what ResamplerNode.tsx draws once a
    // capture is finished and the live in-progress waveform (see
    // getResamplerWaveform above) no longer describes what's loaded for
    // playback. Resolved by (nodeId, index) into the node's section list and
    // served through getSampleWaveformWindow(), never by a raw path from the
    // frontend, the same rule exportResamplerSection() follows and the
    // reason ResamplerSection never crosses the bridge carrying its
    // samplePath. `ok` is false for an unknown/wrong-kind node, an index out
    // of range, or a section file that no longer decodes.
    [[nodiscard]] SampleWaveformWindow getResamplerSectionWaveform (NodeId id, int index, int buckets);

    // Resampler node design ("An Auto button beside Start Offset seeds the
    // value from the graph's reported latency at this node's audio input"):
    // the longest upstream audio-path latency reaching this node's Audio In,
    // in milliseconds. See GraphModel::getUpstreamAudioLatencySamples for
    // how it's derived and why the graph's total latency is the wrong number
    // here. Positive: a latent chain's audio arrives that far after the bar
    // line the capture started on, so the playback start point has to move
    // later by the same amount to land on the musical downbeat, the sign
    // convention Start Offset already uses. Clamped to the Start Offset
    // param's +/-500ms range. 0 for an unknown or wrong-kind node.
    [[nodiscard]] double getResamplerAutoStartOffsetMs (NodeId id) const;

    // Resampler node design: removes section `index`'s descriptor entry. The
    // WAV file is deliberately left on disk (see ResamplerSection: undo has
    // to restore the entry, and can only do that if the file still exists).
    // If the deleted section was the selected one, selection moves to the
    // nearest remaining section (preferring the one that took its place,
    // falling back to the new last section, or -1 if none remain) and the
    // live processor is republished. False for an unknown/wrong-kind node or
    // an out-of-range index.
    [[nodiscard]] bool deleteResamplerSection (NodeId id, int index);

    // Resampler node design: renames section `index` — descriptor + persist
    // only, no live-processor effect. False for an unknown/wrong-kind node
    // or an out-of-range index.
    [[nodiscard]] bool renameResamplerSection (NodeId id, int index, juce::String name);

    // Resampler node design: fires or releases the live
    // ResamplerPlaybackProcessor's voice directly (see
    // ResamplerPlaybackProcessor::triggerFromUi for why this bypasses the
    // param/undo system entirely). Silently ignores an unknown/wrong-kind
    // node or one with no live processor.
    void triggerResamplerPlayback (NodeId id, bool on);

    [[nodiscard]] const juce::String& getLastResamplerExportError() const noexcept { return lastResamplerExportError; }

    // Resampler node design: copies the SELECTED section's WAV file to
    // `destination` verbatim (no re-encode), same "resolve through the
    // node's tracked state, never a raw path from the frontend" contract as
    // exportRecorderTake(). False (with getLastResamplerExportError()
    // explaining why) for an unknown/wrong-kind node, an out-of-range index,
    // a file no longer on disk, or a failed copy.
    bool exportResamplerSection (NodeId id, int index, const juce::File& destination);

    // Resampler node design: "Convert to Sampler" (replace = true) /
    // "Copy to Sampler" (replace = false), see the design spec's
    // "Convert to Sampler" section. Creates a NodeKind::Sampler node, loads
    // the SELECTED section's samplePath into it (reusing loadSample's
    // decode/cache path), sets its Start fraction and Gain from this node's
    // Start Offset/Play Gain, and turns OneShot on for a non-looping
    // section, or Classic mode with Loop on for a looping one (a Sampler
    // One-Shot voice never loops). Replace mode additionally rewires Trigger In -> MIDI In and
    // Audio Out -> Audio Out before deleting this node (Audio In edges are
    // dropped, logged, since Sampler has no audio input). One undo
    // transaction, modeled on duplicateNode()'s single-transaction shape.
    // Returns invalidNodeId (logged, not thrown) for an unknown/wrong-kind
    // node, no section selected, or a missing/unreadable file.
    [[nodiscard]] NodeId convertResamplerToSampler (NodeId id, bool replace, juce::Point<float> offset,
                                                     double sampleRate, int blockSize);

    using SamplerPlaybackChange = loom::SamplerPlaybackChange;

    using MidiClockLedChange = loom::MidiClockLedChange;

    using AudioLoopPlaybackChange = loom::AudioLoopPlaybackChange;

    using MidiSwitchStateChange = loom::MidiSwitchStateChange;

    using AudioSwitchStateChange = loom::AudioSwitchStateChange;

    using SequencerAnchorChange = loom::SequencerAnchorChange;

    using ResamplerLiveState = loom::ResamplerLiveState;

    using AllNodeStateSnapshot = loom::AllNodeStateSnapshot;

    // One getAllNodes() traversal feeding all fifteen outputs the old
    // syncPluginParams/syncLfoPhases/syncEnvelopePhases/syncCurveLfoPhases/
    // syncCompressorGainReduction/pollFilterSpectrum/pollRecorderState/
    // pollMidiRecorderState/pollSamplerPlayback/pollAudioLoopPlayback/
    // pollMidiSwitchState/pollAudioSwitchState/syncModulatedValues/
    // pollSequencerAnchor each ran their own separate full pass for.
    // timerCallback() now calls this once per ~30Hz tick instead of fifteen
    // times. pollEdgeMeters() is untouched: it iterates edges, not nodes.
    [[nodiscard]] AllNodeStateSnapshot pollAllNodeState();

    // Only call this once per drag gesture (e.g. on drag-stop), not per
    // mouse-move frame. Per §2.3, rapid edits should be batched rather than
    // hitting the ValueTree/UndoManager on every intermediate frame. Each
    // call here is one undo step.
    void moveNode (NodeId id, juce::Point<float> position);

    // A whole drag gesture, every dragged node at once, as one undo step.
    void moveNodes (const std::vector<NodeMove>& moves);

    // Overview panel: toggles whether `id` is referenced on the Overview
    // canvas. Shaped like moveNode above: updates the GraphModel-held
    // descriptor and the ProjectState tree, one undo step. Switching false
    // -> true with overviewPosition never previously set leaves it at
    // {0, 0}; the frontend supplies a real position immediately (see the
    // design spec's "Adding a reference" section). Silently ignores an
    // unknown `id`, same contract as moveNode.
    void setNodeInOverview (NodeId id, bool inOverview);

    // Parallel graph render: the plugin node context menu's "Audio thread
    // only" toggle (audit item A7). One undo step.
    void setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly);

    // --- Arrangement panel (the removed spec 2026-11-05-arrangement-panel-design (git history)) ---

    // The live, normalized arrangement. Message thread only.
    [[nodiscard]] const ArrangementState& getArrangement() const noexcept { return arrangement; }

    // Wholesale replace: normalizes `next` against the live graph, mirrors
    // it into ProjectState as ONE undo step and republishes it to the
    // transport and every switch lane. Every committed panel edit goes
    // through here. Returns false, changing nothing, when a lane would
    // flatten past arrangementLimits::maxFlatSegments (the UI shows a toast).
    // An edit that normalizes to the current state opens no undo step.
    bool setArrangement (ArrangementState next);

    using AudioLoopTracksEdit = loom::AudioLoopTracksEdit;

    // setArrangement plus any number of setAudioLoopTracks as ONE undo step:
    // the Arrangement panel's selection can span lanes and Audio Loops, and
    // a group move or delete must undo in one go. Refused as a whole,
    // changing nothing, on setArrangement's limit or on a bad node id.
    bool setArrangementAndAudioLoops (ArrangementState next, const std::vector<AudioLoopTracksEdit>& edits);

    // Adds or removes `id`'s lane, one undo step. A new lane gets one Auto
    // clip over the whole song (gaps are Off), so adding a switch never
    // changes what it does; with no song end yet, the end is set to
    // defaultArrangementSongBars first. An AudioLoop or PianoRoll gets a
    // lane of its own kind instead, with no clips (the node keeps its own
    // clips or notes) and a default song end long enough to hold them all;
    // the lane puts the node in arrangement mode. False for any other node kind, or when already in
    // the requested state.
    bool setNodeInArrangement (NodeId id, bool inArrangement);

    // Requests a transport seek to `ppq` beats, applied by the audio thread
    // at its next sub-block. Works playing or stopped; no undo.
    void seekTransport (double ppq);

    // Reattaches one detached lane immediately (the lane's Resume button).
    // No undo: detach state is never saved.
    void resumeArrangementLane (NodeId id);

    // Lanes a live manual pick detached until the next Stop. Never saved.
    [[nodiscard]] const std::set<NodeId>& getDetachedArrangementLanes() const noexcept { return detachedArrangementLanes; }

    // The Arrangement panel's Live switch. Live plays the graph as if the
    // arrangement were empty: no song end, no loop region, switches run
    // their own Mode, automation lanes let go of their knobs, Audio Loops
    // loop again. The arrangement itself is kept, untouched. Leaving Live
    // reattaches every lane, like Stop. Going Live disarms Record; arming
    // Record leaves Live. Saved with the project, no undo.
    void setArrangementLive (bool live);
    [[nodiscard]] bool isArrangementLive() const;
    // What playback follows: Live, unless a song export overrides it.
    [[nodiscard]] bool arrangementPlaysLive() const;

    // Arrangement automation (the removed spec 2026-11-05-arrangement-automation-design (git history)). Adds or removes the automation lane of a
    // knob, one undo step. A Group's mirrored knob resolves to the real
    // param it mirrors. A new lane gets one clip over the whole song, flat
    // at the knob's current value, so adding it changes nothing audible;
    // with no song end yet, the end is set first. False for an unknown,
    // stepped or already-in-that-state param, or past the lane limits.
    bool setParamInArrangement (NodeId id, uint32_t paramId, bool inArrangement);

    // Reattaches one detached automation lane (its Resume button).
    void resumeAutomationLane (NodeId id, uint32_t paramId);

    // Automation lanes a live knob move detached until the next Stop.
    [[nodiscard]] const std::set<std::pair<NodeId, uint32_t>>& getDetachedAutomationLanes() const noexcept
    {
        return detachedAutomationLanes;
    }

    // For the 30Hz arrangement-live push: the clip in effect on every lane
    // at the transport's current position, by clip id, keyed by lane:
    // "nodeId" for a switch lane, "nodeId:paramId" for an automation lane.
    // A lane in a gap is left out. Empty while stopped.
    [[nodiscard]] std::map<juce::String, uint32_t> getCurrentArrangementSegments() const;

    // --- Automation record (the removed spec 2026-11-07-automation-record-design (git history)) ---
    //
    // The top bar's Record button. Session state: never saved, never undo-
    // tracked; load and New Project turn it off. Disarming during a run
    // closes and commits every open take at the current position (punch
    // out). A run is Record on while the transport plays. Arming while
    // Live switches back to the arrangement first.
    void setArrangementRecord (bool armed);
    [[nodiscard]] bool isArrangementRecordArmed() const noexcept { return recordArmed; }
    [[nodiscard]] bool isRecordRunActive() const;

    // The 30Hz tick: closes takes at a loop wrap or a song-end auto-stop the
    // audio thread made, and drains the Clips nodes' landing queues.
    void pollArrangementRecording();

    using RecordingTakeView = loom::RecordingTakeView;
    [[nodiscard]] std::vector<RecordingTakeView> collectRecordingTakes();

    // Bumped by every commit, so the UI knows to refetch the arrangement.
    [[nodiscard]] uint32_t getRecordingCommitCount() const noexcept { return recordCommitCount; }

    // Toast messages raised since the last call (lane limit, clip limit).
    [[nodiscard]] juce::StringArray consumeRecordingNotices();

    // True while (nodeId, paramId) has an open take (the knob's red dot).
    [[nodiscard]] bool isParamRecording (NodeId nodeId, uint32_t paramId) const
    {
        return openAutomationTakes.count ({ nodeId, paramId }) != 0;
    }

    // Overview panel: moveNode's counterpart for a node's position within
    // the Overview canvas specifically, independent of canvasPosition, so
    // dragging a reference around in the Overview never touches the node's
    // position on the main graph canvas. Only call once per drag gesture,
    // same "batch topology/layout edits" precedent as moveNode. Silently
    // ignores an unknown `id`.
    void setOverviewNodePosition (NodeId id, juce::Point<float> position);

    // moveNodes()'s Overview counterpart: one undo step per gesture.
    void setOverviewNodePositions (const std::vector<NodeMove>& moves);

    // Classic node-editor "duplicate" (Blender's Shift+D): a full-fidelity
    // clone of an existing node, offset by `offset`, as a single undo step.
    // For a PluginInstance this clones the plugin's exact internal state
    // (captured live via getStateInformation(), not the descriptor's
    // pluginState field, which is normally empty outside a save/reload, see
    // the .cpp), its exposed/mapped params, and any enabled secondary
    // buses; for a Sampler, the loaded sample file is re-decoded onto the
    // new node too (reuses loadSample()). Every other kind's params (and a
    // PianoRoll's pattern) come along for free via GraphModel::addNode()'s
    // restore path. `sampleRate`/`blockSize` are only used for the
    // PluginInstance branch, same reason undo()/redo() need them.
    //
    // Duplicating a Group deep-copies its entire contents (every member,
    // recursively including nested sub-groups and their Group Input/Output
    // children) rather than producing an empty shell, see
    // duplicateNodeNoTransaction()'s comment for how. Returns invalidNodeId
    // for an unknown `id`.
    [[nodiscard]] NodeId duplicateNode (NodeId id, juce::Point<float> offset,
                                        double sampleRate, int blockSize);

    // Batch form: duplicates every id in `ids` as one undo step (not one per
    // node), and, unlike calling duplicateNode() once per id from outside,
    // also re-creates any edge whose endpoints are both within `ids`,
    // reconnecting the fresh copies to each other the same way the originals
    // were wired (a Control edge's modulation depth carried over too). An
    // edge with only one endpoint inside `ids` is left alone: the duplicate
    // simply isn't wired to whatever's outside the batch, matching a
    // lone-node duplicateNode() call. Any id in `ids` that's a Group is
    // deep-copied per duplicateNode()'s contract. Unknown ids are skipped
    // (logged), not fatal to the rest of the batch. Returns the new ids in
    // the same order as `ids` (an unknown/failed source is omitted, so the
    // result can be shorter).
    [[nodiscard]] std::vector<NodeId> duplicateNodes (const std::vector<NodeId>& ids, juce::Point<float> offset,
                                                       double sampleRate, int blockSize);

    // --- Node presets ---
    using PresetSaveResult = loom::PresetSaveResult;

    // Snapshots `id`'s full current descriptor: every param value plus every
    // kind-specific field (Sampler's samplePath, PianoRoll/Sequencer/
    // MidiRecorder's midiNotes, CurveLfo's curvePoints, MidiSwitch/
    // AudioSwitch's rotation/weights, AudioLoop's tracks, ButtonMacro's
    // buttons, the same full-descriptor reuse duplicateNode() relies on)
    // plus, for a PluginInstance, a freshly captured getStateInformation()
    // blob (live-captured here, not read from the descriptor's `pluginState`
    // field, which is normally empty outside a save/reload). Written to a
    // new file under PresetListing.h's presetGroupFolder(), named via
    // nextAvailablePresetName() after the node's current (user-editable)
    // `name`, falling back to the generic "Preset"/"Preset 2"/... sequence
    // only when the node was never renamed, since this codebase has no
    // blocking name-prompt dialog to ask first. Modulation routing (Control
    // edges) and MIDI mappings targeting the node are never captured; both
    // live entirely outside NodeDescriptor.
    //
    // Rejects Group/GroupInput/GroupOutput (no live processor, and not part
    // of the addable node catalogue a preset could be dropped back as).
    // Unlike this class's usual "silently ignore an unknown node" mutator
    // convention, a real I/O failure (disk full/permissions) IS reported via
    // `error`: this is a user-visible save action, matching
    // saveProjectToFile()'s bool-failure-surfaced contract.
    //
    // `presetsRoot` defaults to the real per-machine PresetListing::
    // presetsRootFolder(); production code (MainComponent) never passes it.
    // Tests pass an explicit temp directory, same hazard AppSettings'
    // customSettingsFile constructor overload avoids: round-tripping through
    // the real folder would read/write whatever the actual developer
    // machine has saved there.
    //
    // `forcedName` non-empty is the right-click "Make Default Preset" path:
    // the preset takes that exact display name (no "Preset 2" sequence),
    // OVERWRITES any existing preset of that name in the same group rather
    // than minting a new file, and deliberately does NOT bake in the source
    // node's custom label (a default is about param values, not a name; a
    // node later created from it keeps its normal kind label).
    [[nodiscard]] PresetSaveResult saveNodeAsPreset (NodeId id, juce::File presetsRoot = presetsRootFolder(),
                                                     juce::String forcedName = {});

    // The inverse of saveNodeAsPreset(): loads the full NodeDescriptor
    // snapshot from `presetFile` and materializes it as a brand-new live
    // node at `position`/`parentGroupId`, as ONE undo step (same atomic
    // single-call contract as duplicateNode(), deliberately not a
    // create-then-configure two-step the way a plugin-catalogue palette
    // drop is today). A PluginInstance preset re-instantiates the plugin
    // fresh (loadPluginInto(), same as duplicateNodeNoTransaction's
    // PluginInstance branch) and restores its captured pluginState blob
    // directly; the state was already captured at save time. A Sampler
    // preset re-loads its samplePath (loadSample()). Every other kind
    // materializes generically via graphModel.addNode() alone, same as
    // duplicateNodeNoTransaction's "else" branch.
    //
    // Returns invalidNodeId (logged, not thrown) for a missing/corrupt
    // preset file, or a PluginInstance preset whose plugin fails to reload
    // (e.g. uninstalled since the preset was saved) — same graceful-failure
    // path loadPluginInto() already gives duplicateNode()/instantiatePlugin()
    // for exactly this case.
    [[nodiscard]] NodeId createNodeFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                               NodeId parentGroupId, double sampleRate, int blockSize);

    // Rewrites only the `name` property inside `presetFile`; its path never
    // changes (see PresetListing.h's uniquePresetFile()), so a preset's
    // identity as seen by the frontend (its `path`) is stable across a
    // rename. `newName` is trimmed; a blank result is rejected as a no-op,
    // mirroring GroupNode.tsx's inline-rename contract. False for a
    // missing/unreadable file.
    [[nodiscard]] bool renamePresetFile (const juce::File& presetFile, const juce::String& newName);

    // Plain file delete. False if the file didn't exist or couldn't be
    // deleted (permissions).
    [[nodiscard]] bool deletePresetFile (const juce::File& presetFile);

    // --- Group presets ---
    // Snapshots a Group node's entire contents, recursively at any nesting
    // depth: every member (a member that's itself a Group brings its own
    // members along, no special-case code needed), every internal edge (an
    // edge is captured iff both endpoints are in the captured set, which
    // handles the group's outer boundary and every nested group's boundary
    // identically), and every exposed-parameter mirror (riding along on each
    // captured node's params, see ParamDescriptor::groupExposedFromNode).
    // Unlike saveNodeAsPreset() above, ids and canvas positions are kept
    // verbatim, not zeroed: edges and parentGroupId/groupExposedFromNode
    // references need something to point at, and the translation to the
    // eventual drop point happens once, at restore time
    // (createGroupFromPreset).
    //
    // Excluded from capture, same "outside this project" reasoning as
    // saveNodeAsPreset(): MIDI mappings targeting any member, and any
    // edge/exposure crossing the top group's outer boundary.
    //
    // Rejects any `groupId` that isn't NodeKind::Group (mirrors
    // saveNodeAsPreset's Group/GroupInput/GroupOutput rejection, inverted).
    // Written to its own root tag ("LoomGroupPreset", distinct from
    // saveNodeAsPreset's "LoomPreset") so the two formats can never be
    // confused, see PresetListing.h's presetGroupFolder.
    [[nodiscard]] PresetSaveResult saveGroupAsPreset (NodeId groupId, juce::File presetsRoot = presetsRootFolder());

    // The inverse of saveGroupAsPreset(): restores a captured group as a
    // brand-new Group elsewhere, as ONE undo step covering every node and
    // edge it creates (same atomic-whole-gesture contract as createGroup()
    // and createNodeFromPreset()). Every captured id (the top Group's, and
    // every nested sub-group's) is remapped through a freshly-minted idMap;
    // nothing from the original project's live ids survives. `position`
    // places the top Group; every other captured node's canvas position is
    // offset by the same delta, so the captured layout's relative shape
    // survives. `parentGroupId` becomes the restored top Group's parent
    // (overriding whatever was captured, like createNodeFromPreset() does
    // for its one node); every other restored node's parentGroupId is
    // remapped through idMap instead, since a captured node's parent is
    // necessarily also in the captured set.
    //
    // Returns invalidNodeId (logged, not thrown) for a missing/corrupt
    // preset file. A captured PluginInstance member whose plugin fails to
    // reload is logged and left out of the restore (and any edge that
    // referenced it drops too) rather than failing the whole group, the
    // same "unusable, not fatal" outcome loadPlugin()/reloadLivePluginNodes()
    // give a single vanished plugin elsewhere.
    [[nodiscard]] NodeId createGroupFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                                NodeId parentGroupId, double sampleRate, int blockSize);

    // The Files tab's drop of nodes picked inside a .loomproj on disk, the
    // other project's own saved state, never opened or touched. `sourceIds`
    // are that file's ids (ProjectFileContents.h lists them). Each one lands
    // as a brand-new copy at `parentGroupId`, ONE undo step for the whole
    // drop, with their top-left corner at `position` so the picked nodes
    // keep their relative layout. A picked Group brings its whole subtree
    // along. Picking a Group and a member of it copies the member once, as
    // part of the Group. An edge is kept iff both ends are copied, the rule
    // saveGroupAsPreset() uses, so wires to anything left behind are dropped.
    // Returns the new top-level ids. Empty (logged) for a missing/corrupt
    // file. A GroupInput/GroupOutput id is skipped, and a plugin that won't
    // reload is left out with its wires, see createGroupFromPreset().
    [[nodiscard]] std::vector<NodeId> importNodesFromProject (const juce::File& projectFile,
                                                              const std::vector<NodeId>& sourceIds,
                                                              juce::Point<float> position, NodeId parentGroupId,
                                                              double sampleRate, int blockSize);

    // --- Node grouping ---
    // Collapses `memberIds` into one new NodeKind::Group node, auto-creating
    // exactly one NodeKind::GroupInput and one NodeKind::GroupOutput as its
    // children. The Group's canvasPosition is the members' bounding-box
    // top-left. Every id in `memberIds` (which may itself already be a
    // Group — this is how nesting one group inside another happens) gets
    // reparented to the new group.
    //
    // Any edge that already connected a member to a node OUTSIDE
    // `memberIds` is then rewritten rather than left as-is: a direct edge
    // naming an external node and a now-internal member would still be live
    // (wireLiveConnection doesn't care about parentGroupId) but would become
    // permanently invisible on canvas (both endpoints are never in the same
    // scope at once, see Canvas.tsx's visibleEdges filter), which reads as
    // "grouping silently dropped my connection" even though audio is still
    // flowing. Instead, for each such crossing edge, a matching port is
    // auto-created on the Group Input (for an edge that fed a member's
    // input) or Group Output (for one a member fed), named after the
    // member's port, and the one old edge is replaced by two new ones:
    // external <-> Group (visible outside the group) and GroupInput/Output
    // <-> member (visible inside it). Only Audio/Midi crossing edges are
    // rewired this way; a Control (modulation) edge is left as it was,
    // matching the documented gap that Control-kind group ports don't yet
    // route modulation across the boundary (see AGENTS.md/status.md).
    // Extending that is separate work, not a silent misrouting risk the way
    // leaving Audio/Midi alone would have been.
    //
    // All of this (the three new nodes, every member's reparenting, and
    // every crossing edge's replacement) is one undo step (see
    // ProjectState::appendNode). Returns invalidNodeId (logged, not thrown)
    // if `memberIds` is empty or names an unknown node.
    [[nodiscard]] NodeId createGroup (std::vector<NodeId> memberIds, juce::String name);

    // The Palette's "Group" entry: creates an empty Group (its own
    // GroupInput/GroupOutput, no members) directly, rather than collapsing
    // an existing selection. createGroup() above keeps its empty-memberIds
    // guard/"collapse a selection" contract unchanged; this is a separate
    // method, not a relaxed createGroup(), so that guard never has to be
    // reasoned about differently by its existing callers. Same
    // three-node/one-undo-step shape as createGroup()'s node-creation
    // portion, without any member-reparenting or crossing-edge-rewiring step
    // since there are no members yet. Always succeeds; returns the new
    // Group's id.
    [[nodiscard]] NodeId createEmptyGroup (juce::Point<float> canvasPosition, NodeId parentGroupId,
                                           juce::String name = "Group");

    // Dissolves a Group but KEEPS its members: each ordinary member is
    // reparented to the group's parentGroupId (so ungrouping a nested group
    // promotes its members one level up, not to root), the group's Group
    // Input/Output children are removed, then the group itself. One undo
    // step. The only path that promotes members; removeNode() above deletes
    // them along with the group. Returns false for an unknown node or one
    // that isn't a Group.
    [[nodiscard]] bool ungroupNode (NodeId groupId);

    // Renames a Group node's display label. Returns false for an unknown
    // node or one that isn't a Group.
    [[nodiscard]] bool renameGroup (NodeId groupId, juce::String name);

    // --- Math node ---
    // Adds/removes the highest input of a Math node, one undo step each.
    // See GraphModel::addMathInput/removeMathInput. false for an unknown
    // node, a non-Math kind, or the 2..8 input bounds.
    [[nodiscard]] bool addMathInput (NodeId nodeId);
    [[nodiscard]] bool removeMathInput (NodeId nodeId);

    // --- MIDI Splitter node ---
    // Appends an output, or removes one and renumbers the rest, one undo
    // step each. See GraphModel::addMidiSplitterOutput/
    // removeMidiSplitterOutput. false for an unknown node/port, a
    // non-MidiSplitter kind, or the 2..8 output bounds.
    [[nodiscard]] bool addMidiSplitterOutput (NodeId nodeId);
    [[nodiscard]] bool removeMidiSplitterOutput (NodeId nodeId, PortId portId);

    // --- Macro node ---
    // Adds one knob (a Control Out port + its own 0..1 knob) to a Macro
    // node, as one undo step. See GraphModel::addMacroKnob for what's minted
    // and MacroProcessor.h for the node itself. Returns false for an unknown
    // node, a non-Macro kind, or one already at MacroProcessor::maxKnobs
    // (16).
    [[nodiscard]] bool addMacroKnob (NodeId nodeId);

    // Removes knob `knobIndex` (1-based) from a Macro node, dropping any
    // modulation edge wired out of that knob's Control port, as one undo
    // step. Returns false for an unknown node/kind/index, or for the node's
    // last remaining knob (a Macro with zero knobs would be an unusable
    // empty box, see GraphModel::removeMacroKnob). Removing a knob
    // RENUMBERS the ones above it, since a Macro's knob ids are dense and
    // positional; the caller should re-read the descriptor rather than
    // assume ids are stable across this call.
    [[nodiscard]] bool removeMacroKnob (NodeId nodeId, int knobIndex);

    // Renames knob `knobIndex` (1-based) on a Macro node: both the knob's
    // label and its matching Control Out port's, kept in lockstep. One undo
    // step. Returns false for an unknown node/kind/index.
    [[nodiscard]] bool renameMacroKnob (NodeId nodeId, int knobIndex, juce::String name);

    // Renames a Macro node itself (its display label). One undo step.
    // Returns false for an unknown node or one that isn't a Macro. The
    // direct counterpart of renameGroup above, for the other NodeKind that
    // has a user-editable NodeDescriptor::name.
    [[nodiscard]] bool renameMacroNode (NodeId nodeId, juce::String name);

    // --- Button Macro node ---
    // Adds one button (a Control Out + Midi Out port pair) to a Button
    // Macro node, as one undo step. See GraphModel::addButtonMacroButton for
    // what's minted and ButtonMacroButtonProcessor.h for the node itself.
    // Returns false for an unknown node, a non-ButtonMacro kind, or one
    // already at ButtonMacroButtonProcessor::maxButtons (16). Node-level
    // rename reuses the generic renameNode() below, no bespoke
    // renameButtonMacroNode, unlike Macro's renameMacroNode above (which
    // predates the generic rename path).
    [[nodiscard]] bool addButtonMacroButton (NodeId nodeId);

    // Removes button `buttonId` from a Button Macro node, dropping any
    // modulation/MIDI edge wired out of either of its two ports, as one undo
    // step. Returns false for an unknown node/kind/button id, or for the
    // node's last remaining button (a Button Macro with zero buttons would
    // be an unusable empty box, see GraphModel::removeButtonMacroButton).
    // Unlike Macro's removeMacroKnob, a surviving button's id is never
    // renumbered, see GraphModel.h's ButtonMacroButtonGrowth comment for why
    // there's nothing dense to keep tidy here.
    [[nodiscard]] bool removeButtonMacroButton (NodeId nodeId, uint32_t buttonId);

    // Renames button `buttonId` on a Button Macro node — both the button's
    // own label and its Control Out port's, kept in lockstep (its Midi Out
    // port keeps its own "(MIDI)"-suffixed name — see GraphModel::
    // addButtonMacroButton's own port-naming choice). One undo step.
    // Returns false for an unknown node/kind/button id.
    [[nodiscard]] bool renameButtonMacroButton (NodeId nodeId, uint32_t buttonId, juce::String name);

    // Writes `down` straight into button `buttonId`'s own live
    // ButtonMacroButtonProcessor — live-audio-only, no undo transaction,
    // the same "operational, not a document edit" contract
    // queueMidiSwitchInput above already follows (see the design spec's
    // "Why button press bypasses the param system"). Silently ignores an
    // unknown node, a non-ButtonMacro kind, or an unknown button id.
    void pressButtonMacroButton (NodeId nodeId, uint32_t buttonId, bool down);

    // Adds one named, typed port to a Group Input or Group Output node
    // (`ioNodeId` must be one of those two kinds), and mirrors it onto the
    // parent Group's port list too, with the direction flipped (an
    // In-direction port on the Group means "external nodes wire into this,
    // it feeds a GroupInput child's matching Out-direction port," and
    // symmetrically for GroupOutput). See GraphTypes.h's NodeKind::Group
    // comment and GraphModel::wireLiveConnection's redirect. Both the I/O
    // node's port and the Group's mirrored copy share the same PortId. One
    // undo step. Returns the new port id, or 0 for an unknown/wrong-kind
    // `ioNodeId`.
    [[nodiscard]] PortId addGroupPort (NodeId ioNodeId, PortKind kind, juce::String name);

    // Removes a port previously added via addGroupPort, from the I/O node's
    // port list and the parent Group's mirrored copy, each of which
    // independently drops whatever edge was wired into it (internal
    // I/O-node<->member edge, and/or external outside-node<->Group edge, see
    // GraphModel::setNodePorts's "silently drop edges that no longer make
    // sense" contract). One undo step. Returns false for an unknown
    // `ioNodeId`/`portId`.
    [[nodiscard]] bool removeGroupPort (NodeId ioNodeId, PortId portId);

    // Renames a port previously added via addGroupPort, on both the I/O
    // node's own entry and the parent Group's mirrored one. One undo step.
    // Returns false for an unknown `ioNodeId`/`portId`.
    [[nodiscard]] bool renameGroupPort (NodeId ioNodeId, PortId portId, juce::String name);

    // Undoes/redoes the last tree mutation, then resyncs GraphModel from the
    // tree via ProjectState::loadInto(). This is the one place (besides
    // loadProjectFromFile) that resync happens, since forward operations
    // above keep both in step directly.
    //
    // M8, §7: also reloads a live juce::AudioPluginInstance for every
    // PluginInstance node the resync touches, restoring its captured state,
    // see reloadLivePluginNodes(). That needs sampleRate/blockSize the same
    // way loadPlugin() does (ProjectController has no device of its own to
    // ask), which is why these two calls take them too; GraphBridge's
    // handleUndo/handleRedo pass the current device's.
    //
    // A plugin node the restored tree still describes the same way (same
    // plugin, sandbox mode, buses and ports) is not reloaded at all: its
    // live instance stays in the graph through GraphModel::clear()'s keep
    // set, keeps its open editor, and only gets the param values the step
    // changed. Only a plugin whose shape changed, or a crashed sandbox, is
    // re-instantiated through reloadLivePluginNodes().
    //
    // For those, captures the live state BEFORE the resync tears the
    // live graph down (GraphModel::clear(), inside loadInto()), and attaches
    // a TouchedNodeTracker (a scoped juce::ValueTree::Listener) around the
    // projectState.undo()/redo() call to learn exactly which node id(s) this
    // step touched. Both are passed to reloadLivePluginNodes() so a plugin
    // node this undo/redo step didn't touch comes back with the exact state
    // it already had rather than a stale/empty saved value. Without this,
    // every plugin's live parameters visibly reset on every undo/redo, not
    // just the one node the step changed.
    void undo (double sampleRate, int blockSize);
    void redo (double sampleRate, int blockSize);

    using UndoOutcome = loom::UndoOutcome;
    [[nodiscard]] const UndoOutcome& getLastUndoOutcome() const noexcept { return lastUndoOutcome; }

    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;

    // --- Persistence (§7, M8) ---
    // Captures every live plugin node's current state (AudioPluginInstance::
    // getStateInformation()) into the tree, then writes the tree's XML to
    // `file`. Deliberately does NOT go through ProjectState::saveFrom() (a
    // GraphModel -> tree snapshot that also wipes undo history, meant for
    // tests and initial load): every mutator above keeps the tree in step
    // with GraphModel incrementally, so the only thing missing at save time
    // is the plugin state blobs, captured directly via
    // ProjectState::setPluginState(). Returns false if the file couldn't be
    // written.
    [[nodiscard]] bool saveProjectToFile (const juce::File& file);

    // The autosave timer's save path (ProjectBridge::maybeAutosave),
    // deliberately not just saveProjectToFile() on a timer, which is what
    // this replaced. Two changes from saveProjectToFile() above, both aimed
    // at the same problem: a large graph could make an autosave tick visibly
    // freeze the whole window (the message thread also owns the native
    // window and the WebView, so anything slow here stalls painting and
    // input, not just audio).
    //
    // First, incremental plugin-state capture: saveProjectToFile() always
    // calls getStateInformation() on every live plugin node,
    // unconditionally, fine for a rare user-initiated Save but not for
    // background autosave, where most plugins in a large project are
    // untouched between two consecutive ticks. This only re-captures a node
    // that's either been touched via the tree since the last save (setParam,
    // a structural edit, or syncPluginParams()'s write-back for an exposed
    // macro knob edited on the plugin's GUI, see saveTouchedTracker's
    // declaration comment) OR currently has a visible native editor window
    // open (pluginGuiManager.isEditorOpen), the only way a plugin can change
    // non-exposed internal state with no trace in the tree. A node matching
    // neither provably has the same getStateInformation() result already
    // captured, so skipping it is exact, not an approximation.
    //
    // Second, the file write moves off the message thread entirely, see
    // autosaveWritePool's declaration comment. `currentProjectFile`/`dirty`
    // still update synchronously (this call already captured a correct
    // snapshot by the time it returns), so getCurrentProjectFile()/isDirty()
    // reflect the outcome immediately without waiting on the background
    // write.
    void autosaveToFile (const juce::File& file);

    // Reads `file`, replaces the tree with its contents, and resyncs
    // GraphModel from it exactly like undo()/redo(), including reloading
    // every plugin node's live instance and restoring its state. Returns
    // false if the file doesn't exist or doesn't parse as a valid project
    // (the tree/graph are left untouched then).
    [[nodiscard]] bool loadProjectFromFile (const juce::File& file, double sampleRate, int blockSize);

    // Same load from project XML held in memory: File > Examples, whose
    // projects are compiled into Loom.exe. The result is untitled (no
    // current file), so Save asks where to write and autosave stays off.
    [[nodiscard]] bool loadUntitledProjectFromXml (const juce::String& xml, double sampleRate, int blockSize);

    // File > New Project: discards the current in-memory project (no disk
    // write; a caller that wants to keep unsaved work must save first) and
    // replaces it with the same blank-slate starting point the constructor
    // builds: an empty tree, a fresh Output + Mixer pre-wired together, and
    // `defaultTempo` (Settings' General tab value, same as MainComponent's
    // constructor applies at launch) rather than the just-discarded
    // project's tempo. No sampleRate/blockSize needed, unlike
    // loadProjectFromFile()/undo()/redo(): a brand new project has no
    // plugin/sampler nodes to reload live instances for. Reuses undo()/
    // redo()'s teardown shape: close every plugin editor first (their live
    // processors are about to be destroyed by ProjectState::resetToEmpty()
    // -> GraphModel::clear()), then rebuild nextNodeId/dirty/
    // currentProjectFile/saveTouchedTracker exactly like a fresh
    // ProjectController's constructor leaves them. None of the discarded
    // project's undo history survives: resetToEmpty() calls
    // clearUndoHistory() before the default Output+Mixer are rebuilt, so
    // canUndo() reads true afterward (those two addNode() calls open their
    // own transactions), but undoing all the way back bottoms out at that
    // fresh default pair, never reaching into the discarded project.
    void newProject (double defaultTempo);

    // Settings' Autosave feature (§8, M10 polish follow-up): the file most
    // recently passed to saveProjectToFile()/loadProjectFromFile(), or an
    // invalid juce::File{} before the first save/load of this session.
    // There's no "current project" concept anywhere else in this class, so
    // this is the only place that can answer "what file would a bare
    // Ctrl+S/autosave tick write to." MainComponent's autosave timer reads
    // this rather than tracking its own copy so the two can never disagree.
    [[nodiscard]] juce::File getCurrentProjectFile() const noexcept { return currentProjectFile; }

    // True if the tree has changed (any undo-tracked mutation: addNode,
    // setParam, moveNode, ...) since the last saveProjectToFile()/
    // loadProjectFromFile()/autosaveToFile() call, or since construction if
    // none has happened yet. Backs the autosave timer's "don't re-write an
    // unchanged file every interval" check. previewParam()/previewEdgeAmount()
    // never mark this dirty (neither touches projectState), so dragging a
    // knob without releasing it doesn't trigger a save. Also true if the
    // most recent autosaveToFile() call's background disk write failed
    // (autosaveWriteFailed): the in-memory tree and the on-disk file
    // genuinely disagree then, so the next autosave tick retries rather than
    // treating a failed write as a successful one forever.
    [[nodiscard]] bool isDirty() const noexcept { return dirty || autosaveWriteFailed.load(); }

    [[nodiscard]] const GraphModel& getGraphModel() const noexcept { return graphModel; }

    // For LoomAudioEngine to bind to (Source/App/MainComponent.cpp),
    // deliberately separate from getGraphModel()'s const-only surface, which
    // the native-function bridge uses. The audio engine is the one caller
    // that legitimately needs a mutable graph reference to drive
    // processBlock()/prepareToPlay(); nothing here bypasses ProjectController
    // for topology edits, since GraphModel's mutators are still the only
    // thing that adds/removes nodes and connections.
    [[nodiscard]] LoomProcessorGraph& getAudioProcessorGraph() noexcept
    {
        return graphModel.getAudioProcessorGraph();
    }
    [[nodiscard]] const LoomProcessorGraph& getAudioProcessorGraph() const noexcept
    {
        return graphModel.getAudioProcessorGraph();
    }

    // For debugging and M2's acceptance check: the canvas should match this.
    [[nodiscard]] juce::String dumpProjectXml() const;

    // Recorder: the destination folder a fresh take should be written into,
    // re-derived on every call rather than cached. Prefers a
    // "Recorded Takes" folder next to the current project file, so a saved
    // project keeps its takes alongside it; falls back to
    // userApplicationDataDirectory/Loom/Recorded Takes when the project has
    // never been saved. Every recording path (Recorder takes, Mixer channel
    // takes, Resampler sessions, AudioLoop slices) writes here. Public so
    // FilesBridge::handleListFileFolder can pin it as the Samples
    // browser's always-visible "Records" folder. DESIGN NOTE: every live
    // Recorder node in one project shares this one folder/numbering
    // sequence in v1. A per-node subfolder (keyed by NodeId) would need
    // plumbing no other node here needs (a live processor learning its own
    // NodeId), disproportionate to what this node was asked for;
    // "Take N.wav" auto-numbering already guarantees no two takes collide.
    [[nodiscard]] juce::File recordingsFolderForCurrentProject() const;

private:
    GraphModel graphModel;
    ProjectState projectState;

    // Subgraph freeze renders. Declared after graphModel, which it binds, so
    // it is destroyed (stopping its worker) first.
    FreezeRenderer freezeRenderer { graphModel };
    NodeId nextNodeId = 1;

    // Every node inside `groupId`, nested groups' own contents included,
    // deepest membership order unspecified — removeNode()'s Group case is
    // the only caller. Empty for an unknown node or one that isn't a Group.
    // Returned by value rather than walked in place: the caller mutates the
    // very map getAllNodes() hands back a live reference into.
    [[nodiscard]] std::vector<NodeId> collectGroupDescendants (NodeId groupId) const;

    // removeNode()'s body after its freeze check. openUndoStep false folds
    // the removal into a step the caller already opened (dissolveNode).
    void removeNodeImpl (NodeId id, bool openUndoStep);

    // Autosave/isDirty support, see DirtyTracker (ProjectTreeListeners.h).
    DirtyTracker dirtyTracker;
    bool& dirty = dirtyTracker.dirty;

    // See TouchedNodeTracker (ProjectTreeListeners.h).

    // Shared body of undo()/redo(); they differ only in which ProjectState
    // call `isUndo` selects.
    void undoOrRedo (bool isUndo, double sampleRate, int blockSize);
    UndoOutcome lastUndoOutcome;

    // undoOrRedo()'s per-node delta, tried before the full rebuild for a
    // step that changed only the inside of existing nodes (a pattern, a
    // curve, a rename, a stepped param, a sample, a Note's text...), edge
    // amounts/polarity, or the tempo. Each touched node's tree descriptor
    // is compared with its live one: when everything that differs is a
    // field this can push through GraphModel's own setters, the step is
    // applied in place and every live processor survives. Anything else
    // (ports, params added or removed, grouping, tunnels, switch schedules,
    // Recorder/Resampler state, record-arm params) returns false before
    // mutating anything, and the full rebuild runs as before.
    [[nodiscard]] bool tryApplyNodeUndoDelta (const TouchedNodeTracker& touched);

    // One touched node's in-place undo: what differs between its live and
    // tree descriptors, when all of it can go through GraphModel setters.
    // `structural` also allows a Group move and a freeze or unfreeze, which
    // only the partial rebuild below handles (it swaps freeze players).
    struct NodeUndoPlan
    {
        NodeDescriptor target;
        std::vector<std::pair<uint32_t, float>> paramValues;
        std::vector<std::pair<uint32_t, bool>> paramExposed;
        bool audioThreadOnly = false, pattern = false, curve = false, waveform = false, sample = false,
             audioLoop = false, parentGroup = false, freeze = false;
    };
    [[nodiscard]] std::optional<NodeUndoPlan> planNodeUndo (NodeId id, bool structural);
    void applyNodeUndoPlan (const NodeUndoPlan& plan);

    // The step the fast paths refuse (ports or params added or removed,
    // grouping, tunnels, freezes, MIDI mappings...), node by node instead
    // of GraphModel::clear() plus a full load: untouched nodes keep their
    // processors, touched ones are applied in place, keep a running plugin
    // or are rebuilt alone, and only rebuilt nodes reload side state. False
    // when an edge the tree holds could not be restored; the caller then
    // falls back to the full rebuild, which starts from the tree whatever
    // state this left.
    [[nodiscard]] bool tryApplyPartialRebuild (double sampleRate, int blockSize, const TouchedNodeTracker& touched);

    // Into the caller's open undo step: opens none of its own.
    void applyNodeMoves (const std::vector<NodeMove>& moves);

    // --- Arrangement panel internals ---
    ArrangementState arrangement;
    std::set<NodeId> detachedArrangementLanes;
    std::set<std::pair<NodeId, uint32_t>> detachedAutomationLanes;

    // Pause/resume: the song beat the last Stop left, -1 when forgotten.
    // See pause(). Session state, never saved.
    double resumeBeats = -1.0;

    // Every MidiSwitch/AudioSwitch node and its switchable inputs, plus
    // every automatable param (a real node's continuous param), for
    // normalizeArrangement().
    [[nodiscard]] ArrangementTargets collectArrangementTargets() const;

    // A Group's mirrored param resolves to the real (node, param) it
    // mirrors, through any depth of nesting. A plain param is itself.
    [[nodiscard]] std::pair<NodeId, uint32_t> resolveMirroredParam (NodeId id, uint32_t paramId) const;

    // Drops detach entries whose lane no longer exists.
    void pruneDetachedArrangementLanes();

    // The automation half of republishArrangement(): every automation lane
    // becomes a GraphModel::AutomationRouteSpec, detach state included.
    void publishAutomationLanes();

    // A user knob move on an automated param while playing detaches its
    // lane, the knob counterpart of detachArrangementLaneForManualPick.
    // Called through onManualParamEdit outside a record run.
    void detachAutomationLaneForManualEdit (NodeId id, uint32_t paramId);

    // Reads ProjectState's Arrangement child, normalizes it against the live
    // graph and republishes. Load, undo, redo and New Project all end here.
    // Never writes ProjectState.
    void rebuildArrangementFromProjectState();

    // After a graph edit that may have removed a switch or one of its
    // inputs: renormalizes, and if that changed anything mirrors it into
    // ProjectState WITHOUT a new transaction, so it folds into the edit's
    // own undo step. Then republishes.
    void pruneArrangementAfterGraphEdit();

    // Pushes the live arrangement to the transport (song end, loop) and to
    // every switch's lane snapshot, including detach state.
    void republishArrangement();

    // The switch half of republishArrangement(): every MidiSwitch/AudioSwitch
    // gets a fresh lane snapshot (disabled when it has no lane or the song is
    // empty).
    void publishArrangementLanes();

    // Puts every AudioLoop and PianoRoll with a lane of its own in
    // arrangement mode and takes every other one out. Called by
    // publishArrangementLanes() and after a live-node resync.
    void publishNodeArrangementModes();

    // A manual input pick on `id` while the transport plays detaches its
    // lane (spec "Live override"). Called by queueMidiSwitchInput /
    // queueAudioSwitchInput, the single choke point every pick goes through.
    void detachArrangementLaneForManualPick (NodeId id);

    // --- Automation record internals. Message thread only, never saved. ---
    struct AutomationTake
    {
        uint32_t takeId = 0;
        NodeId nodeId = invalidNodeId;
        uint32_t paramId = 0;
        double startBeats = 0.0;
        std::vector<AutomationTakePoint> points;   // song beats, knob-taper fraction
        float valueBeforeTake = 0.5f;              // fraction, for a new lane's flat clip
        size_t pushedPoints = 0;                   // how many points the UI has seen
    };

    struct SwitchTake
    {
        uint32_t takeId = 0;
        NodeId nodeId = invalidNodeId;
        double startBeats = 0.0;
        std::vector<SwitchTakeChange> changes;     // song beats, active input (0 = nothing)
        size_t pushedChanges = 0;
    };

    bool recordArmed = false;
    // A song export renders the arrangement even while Live is on.
    bool songExportOverridesLive = false;
    std::map<std::pair<NodeId, uint32_t>, AutomationTake> openAutomationTakes;
    std::map<NodeId, SwitchTake> openSwitchTakes;
    uint32_t recordJumpCount = 0;      // TransportState::getJumpCount() last seen
    uint32_t nextRecordTakeId = 1;
    uint32_t recordCommitCount = 0;
    bool recordLimitNoticed = false;   // one lane-limit toast per run
    juce::StringArray recordNotices;

    // True while ProjectController itself sets params (plugin editor sync,
    // Resampler-to-Sampler conversion), so those never latch a take.
    bool recordHookSuspended = false;

    // The continuous MIDI Learn mappings, mirrored from
    // syncMidiModulationRoutes(), for the effective value below.
    struct MidiDepthRoute
    {
        uint32_t mappingId = 0;
        NodeId nodeId = invalidNodeId;
        uint32_t paramId = 0;
        float amount = 0.0f;
        bool unipolar = false;
    };
    std::vector<MidiDepthRoute> midiDepthRoutes;

    // A real, continuous, non-mirror param of a non-Group node: what a lane
    // may automate (ArrangementTargets::automatable, for one key).
    [[nodiscard]] bool isAutomatableParam (NodeId nodeId, uint32_t paramId) const;

    // The value heard from (nodeId, paramId) when no lane drives it, as a
    // fraction of the knob's sweep: the knob plus every MIDI mapping's
    // contribution, clamped. Control edges are left out: the curve holds
    // the base value and they still add on top at playback.
    [[nodiscard]] float effectiveParamFraction (NodeId nodeId, uint32_t paramId);

    // Before a hand moves a knob: its effective fraction, when a run could
    // latch it now (the take's valueBeforeTake). Empty otherwise.
    [[nodiscard]] std::optional<float> recordableFractionBefore (NodeId id, uint32_t paramId);

    // The single choke point for "a hand moved this knob": called after the
    // value landed by previewParam, setParam and the MIDI hook. No run:
    // detaches an attached lane while playing, as before. In a run: opens a
    // take on first touch (lane limit permitting), else stamps a point.
    void onManualParamEdit (NodeId id, uint32_t paramId, std::optional<float> fractionBefore);

    // The transport's position in beats, read so a loop wrap is never
    // straddled: any jump the audio thread made is handled first.
    [[nodiscard]] double recordPositionBeats();

    // Closes open takes when the audio thread jumped the clock since last
    // seen: at the song end after an auto-stop, at the loop end after a
    // wrap, else at the last stamp.
    void syncRecordingJumps();

    // Drains the Clips nodes' landing queues into their open switch takes.
    void drainSwitchTakeQueues();

    // Closes every open take at `atBeats` and commits them in one undo
    // step, creating lanes as needed. Reattaches every written lane.
    void closeRecordingTakes (double atBeats);

    // Undo, redo, load, New Project: drop every open take unwritten.
    void dropRecordingTakes();

    // Drops open takes whose node no longer exists.
    void pruneRecordingTakes();

    // Turns a Clips node's landing reports on or off.
    void setSwitchChangeReporting (NodeId id, bool on);

    // Permanently attached in the constructor, alongside dirtyTracker above.
    // See TouchedNodeTracker's comment for why this reuses that type.
    // Accumulates continuously; autosaveToFile() is the only thing that
    // reads or clears it, right after using the set to decide which plugin
    // nodes need a fresh getStateInformation() capture. saveProjectToFile()
    // and loadProjectFromFile() also clear it (alongside `dirty = false`),
    // since both leave every plugin node's captured state fully fresh
    // anyway.
    TouchedNodeTracker saveTouchedTracker;

    // Set (from the autosaveWritePool background thread, inside the job
    // lambda, see that member's comment for why this is safe) whenever
    // autosaveToFile()'s disk write fails, and read/cleared by isDirty()/
    // autosaveToFile() on the message thread so a transient failure (disk
    // full, a network drive dropped, antivirus holding a lock) gets retried
    // on the next autosave tick instead of being treated as a successful
    // save forever.
    std::atomic<bool> autosaveWriteFailed { false };

    // Background worker for autosaveToFile()'s disk write. One thread is
    // enough: autosave writes are infrequent (at most one per configured
    // interval) and must stay strictly ordered relative to each other, which
    // one thread gives for free. juce::ThreadPool's destructor calls
    // removeAllJobs(true, 5000) before anything else runs, blocking until any
    // in-flight job's lambda has returned, so a queued job capturing `this`
    // is safe as long as it never hops further via
    // juce::MessageManager::callAsync (which would escape that guarantee:
    // callAsync returns immediately, so ThreadPoolJob::runJob() would
    // consider the job finished before a callAsync-deferred touch of `this`
    // happens). This member is declared after every other member that job's
    // lambda touches (currentProjectFile/dirty/autosaveWriteFailed
    // included), so they're all still alive while this destructor blocks.
    juce::ThreadPool autosaveWritePool { 1 };

    juce::File currentProjectFile;

    PluginHost pluginHost;
    PluginGuiManager pluginGuiManager;
    PluginScanner pluginScanner;

    // M10 polish: registerBasicFormats() (WAV/AIFF/FLAC/Ogg/MP3) called once
    // in the constructor, shared by loadSample() and
    // reloadLiveSamplerNodes() rather than either constructing its own.
    juce::AudioFormatManager sampleFormatManager;
    juce::String lastSampleError;
    juce::String lastRecorderExportError;   // see exportRecorderTake()'s own comment; mirrors lastSampleError's shape
    juce::String lastMidiRecorderExportError;   // see exportMidiRecorderTake()'s own comment
    juce::String lastResamplerExportError;   // see exportResamplerSection()'s own comment; mirrors lastSampleError's shape

    // Sampler/Granular: decoded files, so a full undo/redo rebuild, a
    // project reload or the same file dropped twice skips the decode and
    // only copies the buffer into the processor (SamplerProcessor::setSample
    // takes ownership of its own copy). Keyed by absolute path. A changed
    // modification time or size re-decodes, so a file edited outside Loom
    // is never served stale. Least recently used entries go first once the
    // total passes sampleDecodeCacheBudgetBytes; the newest entry always
    // stays, even alone over budget. Separate from audioLoopSampleCache
    // below, which is never evicted because clips hold raw pointers into it.
    struct DecodedSample
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 44100.0;
        juce::Time modified;
        juce::int64 fileSize = 0;
        juce::uint64 lastUse = 0;
    };
    static constexpr size_t sampleDecodeCacheBudgetBytes = size_t { 512 } * 1024 * 1024;
    std::unordered_map<juce::String, DecodedSample> sampleDecodeCache;
    juce::uint64 sampleDecodeUseCounter = 0;
    int sampleDecodeCount = 0;   // real decodes only, for tests

    // `file` decoded, from sampleDecodeCache when it is still current.
    // nullopt when the file is missing or unreadable; the caller reports
    // which, as loadSampleLive()/reloadLiveSamplerNodes() already did.
    [[nodiscard]] std::optional<DecodedSample> decodeSampleCached (const juce::File& file);

    // AudioLoop: shared across every AudioLoop node's clips, keyed by
    // absolute path, decoded once via the same sampleFormatManager pipeline
    // loadSample() uses. Many clips (even across different nodes) may
    // reference the same file, and re-decoding one on every
    // setAudioLoopTracks() call would mean far more disk I/O than a
    // drag-drop-heavy arrangement session needs. Never evicted, same
    // "peak memory is an accepted tradeoff" precedent as SamplerProcessor.h's
    // DESIGN NOTE, generalized to however many distinct files end up
    // referenced. The buffer is ref-counted (not owned by a single node) so
    // a raw pointer resolved from it into an AudioLoopProcessor::ResolvedClip
    // stays valid regardless of which node/clip last touched the cache.
    struct AudioLoopCachedSample
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 44100.0;
    };
    std::unordered_map<juce::String, AudioLoopCachedSample> audioLoopSampleCache;

    // A reversed clip's trim/stretch math (renderWindow) reads exactly the
    // same as a forward clip's; it just needs a buffer whose sample order is
    // already reversed. Caching that reversed copy separately (rather than
    // reversing in place, which would corrupt every other clip's forward
    // playback of the same file) is what lets AudioLoopProcessor stay
    // unaware "reversed" exists at all, see AudioLoopClipDescriptor
    // (GraphTypes.h). Keyed by the same absolute path as audioLoopSampleCache
    // above, decoded lazily (built from that cache's forward decode, not a
    // second file read) the first time a reversed clip references it. Same
    // never-evicted tradeoff as the forward cache.
    std::unordered_map<juce::String, AudioLoopCachedSample> audioLoopReversedSampleCache;

    // Decodes (or returns the already-cached decode of) `file`. nullopt for
    // a file that no longer exists or that no registered juce::AudioFormat
    // can read, same failure contract as loadSample(), logged by the caller
    // rather than here (setAudioLoopTracks/reloadLiveAudioLoopNodes each
    // have their own more specific log message). `reversed` selects
    // audioLoopReversedSampleCache instead of the forward cache.
    [[nodiscard]] std::optional<AudioLoopCachedSample> resolveAudioLoopSample (const juce::File& file, bool reversed);

    // Resolves every clip in `tracks` through resolveAudioLoopSample(),
    // shared by setAudioLoopTracks() and reloadLiveAudioLoopNodes() so the
    // two don't duplicate this walk.
    [[nodiscard]] std::vector<AudioLoopProcessor::ResolvedTrack>
        resolveAudioLoopTracks (const std::vector<AudioLoopTrackDescriptor>& tracks);

    // M9: last-reported crashed state per sandboxed node id, for
    // syncPluginCrashState()'s diff. A stale entry for a since-removed node
    // is harmless (node ids are never reused, see nextNodeId) and never
    // looked at again, so removeNode() doesn't need to prune it.
    std::unordered_map<NodeId, bool> lastKnownCrashedState;

    // Node grouping: shared by the public addGroupPort() and createGroup()'s
    // automatic boundary-port creation. The only difference between the two
    // call sites is whether this opens a brand-new undo transaction (a
    // standalone "+ Add Port" gesture) or folds into a transaction its
    // caller already opened (grouping already-wired nodes must cost exactly
    // one undo step for the whole gesture, not one per auto-created port).
    // Otherwise identical to addGroupPort's contract: mints the next port
    // id, appends it to `ioNodeId`'s port list, and mirrors it onto the
    // parent Group's port list with the direction flipped.
    PortId addGroupPortToTree (NodeId ioNodeId, PortKind kind, juce::String name, bool openTransaction);

    // Tunnel: applies (channel, kind) to each listed tunnel in the live
    // graph and the tree as ONE undo step, then drops from the tree every
    // cable the live graph lost. The caller has already validated the
    // change, so a refusal here (a cycle) only skips that one tunnel.
    void applyTunnelChanges (const std::vector<NodeId>& ids, const juce::String& channel, PortKind kind);

    // Every tunnel on `channel`; empty for an empty channel.
    [[nodiscard]] std::vector<NodeId> tunnelsOnChannel (const juce::String& channel) const;

    // Shared body behind both duplicateNode() and duplicateNodes(): does the
    // per-node clone (identical to duplicateNode()'s previous sole body) but
    // opens no transaction of its own, and additionally recurses into a
    // Group's members so a Group id yields a full deep copy rather than an
    // empty shell. Every (old id -> new id) pair minted, at any recursion
    // depth, is recorded into `idMap` so a caller duplicating several
    // nodes/groups at once can afterward find every fresh id and rewire
    // internal edges between them. Every new node's final descriptor (after
    // any post-creation patch-up, notably a PluginInstance's captured
    // pluginState blob, see this method's .cpp comment for why that can't
    // just be re-read out of GraphModel afterward) is also recorded into
    // `finalDescriptors`, keyed by the new id; the caller must persist THESE
    // into the tree, not re-fetch via graphModel.getNodeDescriptor(), or a
    // duplicated plugin's captured state silently reverts to the plugin's
    // default on the next undo/redo. Returns invalidNodeId (logged, not
    // thrown) for an unknown `id`.
    NodeId duplicateNodeNoTransaction (NodeId id, juce::Point<float> offset, double sampleRate, int blockSize,
                                       std::unordered_map<NodeId, NodeId>& idMap,
                                       std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors);

    // Materializes captured <Node>/<Edge> trees as brand-new live nodes, the
    // shared body of createGroupFromPreset() and importNodesFromProject().
    // Every captured id is remapped, every node moves by `delta`. The ids in
    // `topOldIds` take `parentGroupId`, any other node keeps its captured
    // parent through the remap, which must be in the capture. One undo step.
    // Returns old id -> new id for EVERY captured node, including a plugin
    // that failed to reload and so never reached the graph. `sourceName`
    // only labels log lines.
    std::unordered_map<NodeId, NodeId> restoreCapturedNodes (const std::vector<juce::ValueTree>& nodeChildren,
                                                             const std::vector<juce::ValueTree>& edgeChildren,
                                                             const std::unordered_set<NodeId>& topOldIds,
                                                             juce::Point<float> delta, NodeId parentGroupId,
                                                             const juce::String& sourceName, double sampleRate,
                                                             int blockSize);

    // What GraphModel::addNode() can't do by itself for a restored node of
    // the kinds that own decoded audio, buses or a hardware handle. Live
    // only, writes nothing to ProjectState.
    void rehydrateRestoredNode (const NodeDescriptor& desc, const juce::String& sourceName);

    // After a batch of duplicateNodeNoTransaction() calls has populated
    // `idMap` (old id -> new id, for every node minted across the whole
    // operation), re-creates any edge whose original endpoints are both keys
    // of `idMap` (an edge that connected two nodes that both got
    // duplicated), wired between the corresponding new ids instead, carrying
    // over a Control edge's modulation depth. An edge with only one endpoint
    // inside the duplicated set is left alone (the duplicate isn't wired to
    // whatever's outside the batch). Returns the newly created edges
    // (already live in GraphModel) so the caller can mirror them into the
    // tree too.
    std::vector<Edge> reconnectDuplicatedInternalEdges (const std::unordered_map<NodeId, NodeId>& idMap);

    // Mirrors every descriptor in `finalDescriptors` (duplicateNodeNoTransaction()'s
    // out-parameter; see its comment for why these, not a fresh
    // graphModel.getNodeDescriptor() read, must be persisted), and every
    // edge in `newEdges`, into the ValueTree as the single undo step for a
    // duplicateNode()/duplicateNodes() call: the first node opens the
    // transaction (projectState.addNode()), everything else rides the
    // NoTransaction variants so the whole operation costs exactly one undo
    // step no matter how many nodes/edges it minted.
    void mirrorDuplicatedNodesAndEdges (const std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors,
                                        const std::vector<Edge>& newEdges);

    static NodeDescriptor buildDescriptor (NodeKind kind, NodeId id, juce::Point<float> position);
    static NodeDescriptor buildPluginDescriptor (NodeId id, juce::Point<float> position,
                                                 const juce::AudioPluginInstance& instance,
                                                 const juce::PluginDescription& description);

    // M11: the port/pluginInputBuses-building portion of buildPluginDescriptor,
    // factored out so setPluginBusEnabled() can re-derive the same fields
    // against an already-live instance after a bus toggle without
    // duplicating the bus-enumeration logic. Appends to `d.ports`/
    // `d.pluginInputBuses` (does not clear them first) and advances
    // `nextPortId` past whatever it adds, matching buildPluginDescriptor's
    // single-pass id-assignment style.
    static void buildPluginAudioPorts (const juce::AudioProcessor& instance, NodeDescriptor& d, PortId& nextPortId);

    // Shared by loadPlugin()/loadPluginSandboxed()/instantiatePlugin(): the
    // scan-then-instantiate-then-build-descriptor sequence, parametrized by
    // an already-decided node id/position (freshly minted for the first two,
    // an existing empty node's for the third) and whether to run the plugin
    // in-process or in its own sandboxed child process. Adds the result to
    // the live graph (graphModel.addPluginNode) but does NOT touch
    // projectState: callers mirror the result however fits their case
    // (addNode() for a brand new node, replaceNode() for filling in an
    // existing one).
    [[nodiscard]] PluginLoadResult loadPluginInto (NodeId id, juce::Point<float> position, const juce::String& path,
                                                   bool sandboxed, double sampleRate, int blockSize);

    // The second half of loadPluginInto(), taking an already-prepared load
    // (PreparedPluginLoad, see PluginLoadPreparation.h) instead of doing the
    // blocking scan/sandbox-launch itself. loadPluginInto() is just
    // prepareLoadPlugin() followed by this, back to back, on whatever thread
    // it's called from; finishInstantiatePlugin() is the other caller,
    // feeding it a PreparedPluginLoad built earlier on a background thread.
    // Message-thread-only: touches graphModel same as loadPluginInto()
    // always did.
    [[nodiscard]] PluginLoadResult finishLoadPluginInto (NodeId id, juce::Point<float> position, const juce::String& path,
                                                         bool sandboxed, double sampleRate, int blockSize,
                                                         PreparedPluginLoad prepared);

    // The plugin counterpart of addNodeWithDefaultPreset(): if the user has
    // saved a preset named "default" for the plugin identified by
    // `pluginIdentifier`, applies its captured getStateInformation() blob,
    // enabled input buses and cached param values onto the already-loaded
    // live plugin node `id`, and returns true with `presetOut` filled. No-op
    // returning false when there is no such preset (or the file is corrupt).
    // Called from finishInstantiatePlugin() only, before its single
    // replaceNode(), so the whole palette drop stays one undo step. Does not
    // touch projectState itself.
    [[nodiscard]] bool applyDefaultPresetToLoadedPlugin (NodeId id, const juce::String& pluginIdentifier,
                                                         NodeDescriptor& presetOut);

    // M8, §7: the shared resync step behind undo()/redo()/loadProjectFromFile().
    // projectState.loadInto(graphModel), just above each of this method's
    // call sites, only rebuilds metadata for a PluginInstance node; its live
    // juce::AudioPluginInstance isn't something GraphModel can build itself
    // (see NodeKindTraits::createProcessor's PluginInstance gap). This
    // reattaches DSP for every PluginInstance node loadInto() left
    // metadata-only (a node undo/redo kept live is skipped): reloads the plugin fresh from its saved path (through
    // the same isolated-scan safety loadPlugin() uses, §2.1/§8 M6, extended
    // to CLAP by M7), restores its captured pluginState blob via
    // setStateInformation(), and calls graphModel.addPluginNode() to wire it
    // back into the live graph (re-attaching any edges loadInto() restored
    // at the metadata level). A node whose plugin file no longer exists or
    // fails to reload is logged and left metadata-only, the same
    // "unusable, not fatal" outcome loadPlugin() gives an unscannable plugin
    // (§8 M6).
    //
    // `capturedLiveStates` (undo()/redo() only; loadProjectFromFile() leaves
    // it empty) is a node id -> captured-live-state map, taken via
    // getStateInformation() immediately before the resync, for every plugin
    // node that existed both before and after. `touchedNodeIds` (also
    // undo()/redo() only) is the exact set of node ids that specific
    // undo/redo transaction touched, per a TouchedNodeTracker scoped around
    // the projectState.undo()/redo() call. GraphModel::clear() (already
    // called via loadInto() before this runs) unconditionally destroys every
    // plugin's live processor regardless of whether it was touched, so a
    // fresh instance always has to be created here; what these two
    // parameters change is which state gets applied to it. `desc.pluginState`
    // (from the tree this resync just loaded) is only written at an explicit
    // save, so it's stale or empty for a never-saved node regardless of
    // whether this transaction touched it; an earlier fix compared captured
    // state against `desc.pluginState` byte-for-byte and was wrong for
    // exactly this reason. For a node NOT in `touchedNodeIds` (provably
    // untouched by this transaction) with a captured entry, that captured
    // live state is reapplied instead of the possibly-stale tree value, so
    // the node comes back exactly as it already sounded. This is what stops
    // undo/redo from visibly resetting every other plugin's params on every
    // step.
    void reloadLivePluginNodes (double sampleRate, int blockSize,
                               const std::unordered_map<NodeId, juce::MemoryBlock>& capturedLiveStates = {},
                               const std::unordered_set<NodeId>& touchedNodeIds = {});

    // M10 polish: reloadLivePluginNodes()'s counterpart for Sampler nodes,
    // structurally simpler since Sampler is a built-in NodeKind
    // (NodeKindTraits::createProcessor gives it a live processor via the generic
    // loadInto -> addNode -> addLiveNode path, unlike PluginInstance). Just
    // re-reads each Sampler node's samplePath from disk into its
    // already-existing (freshly-constructed, no sample loaded) live
    // processor. Unconditional for every Sampler node on every call, same
    // cost/precedent as reloadLivePluginNodes(): loadInto()'s clear()+rebuild
    // is uniform across every node, so there's no cheaper way to tell
    // whether this node's sample was affected by the undo/redo from here. A
    // missing file is logged and left silent.
    // `only`, when given, limits each reload below to those nodes: a partial
    // undo rebuild (tryApplyPartialRebuild) reloads just what it rebuilt.
    void reloadLiveSamplerNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Drum Kit counterpart to reloadLiveSamplerNodes(), same call sites:
    // re-resolves every pad of every Drum Kit through the sample cache into
    // its live processor. A missing file leaves that pad silent, path kept.
    void reloadLiveDrumKitNodes (const std::unordered_set<NodeId>* only = nullptr);

    // One kit's pads into its live processor (every pad), or one pad. Live
    // only: no descriptor or tree write. Shared by the reload above and the
    // duplicate/preset/restore paths. pushDrumPadLive is false when the
    // pad's file could not be resolved (the pad is cleared live instead).
    void pushDrumKitLive (NodeId id);
    bool pushDrumPadLive (NodeId id, int pad);

    // The common tail of every Drum Kit edit: writes `updated`'s pads and
    // Output-derived ports into GraphModel, mirrors the node into the tree
    // as one undo step, and mirrors any edge a removed pad port dropped.
    void commitDrumKitEdit (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads);

    // AudioLoop counterpart to reloadLiveSamplerNodes() above, same
    // undo/redo/project-load call sites. One extra step no other node kind
    // needs: a live processor rebuilt from scratch by loadInto() always
    // starts with exactly one track bus (AudioLoopProcessor's constructor),
    // so this first calls GraphModel::reconcileAudioLoopTrackBuses() to grow
    // it back up to the descriptor's already-loaded track count before
    // publishing any clip data. Every other node kind's live bus is fixed at
    // construction regardless of descriptor content.
    void reloadLiveAudioLoopNodes (const std::unordered_set<NodeId>* only = nullptr);

    // PianoInput counterpart to reloadLiveSamplerNodes() above, same three
    // call sites (project load, undo, redo). loadInto() rebuilds every
    // PianoInputProcessor from scratch with no device open, so each needs
    // its persisted midiInputDeviceId re-applied via setDevice(). Snapshots
    // every PianoInput descriptor with a non-empty midiInputDeviceId, then
    // dynamic_casts its live processor and re-opens the device. A device
    // that no longer exists is left closed but still desired (setDevice's
    // contract).
    void reloadLivePianoInputNodes (const std::unordered_set<NodeId>* only = nullptr);

    // MidiOutput counterpart to reloadLivePianoInputNodes(), same call sites.
    void reloadLiveMidiOutputNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Opens the device a just-added PianoInput or MidiOutput node's
    // descriptor names on its live processor. Shared by duplicate, preset
    // and restore. No-op for other kinds or an empty id.
    void openLiveMidiDevice (NodeId id, const NodeDescriptor& desc);

    // Resampler node design: reloadLiveSamplerNodes()'s counterpart. A live
    // processor rebuilt from scratch by loadInto() starts with nothing
    // published, so this re-decodes and re-publishes whichever section is
    // currently selected (resamplerSelectedSection) into the
    // freshly-constructed ResamplerPlaybackProcessor. A missing/unreadable
    // file is logged and left silent.
    void reloadLiveResamplerNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Subgraph freeze, after a load or a rebuilding undo/redo: puts every
    // processor's suspension back in line with its descriptor, and loads
    // each target's player from its file. A missing file leaves the set
    // frozen and silent; Unfreeze recovers it.
    void reloadLiveFreezes (const std::unordered_set<NodeId>* only = nullptr);

    // Decodes target's freezeFile and installs it as the target's player.
    bool loadFreezePlayer (NodeId target);

    // Freeze lock checks. A wire is locked when it feeds a frozen node, or
    // leaves a frozen member other than the target (the set's outputs are
    // the target's alone). A node is locked when it, or anything inside it
    // when it is a Group, is frozen.
    [[nodiscard]] bool freezeLocksEdge (NodeId from, NodeId to) const;
    [[nodiscard]] bool freezeLocksNodeOrContents (NodeId id) const;
    [[nodiscard]] bool edgeLockedByFreeze (EdgeId id) const;

    // The node is frozen, or the param is a Group's exposed mirror whose
    // real param, followed through nested mirrors, sits on a frozen node.
    [[nodiscard]] bool freezeLocksParam (NodeId id, uint32_t paramId) const;

    // True, with a log line, when node `id` is frozen: every kind-specific
    // editor (patterns, samples, curves, switch schedules, pads, port adds)
    // calls this first and refuses the edit, so the backend enforces the
    // lock the UI shows. `what` names the refused call in the log.
    [[nodiscard]] bool refuseFrozenEdit (NodeId id, const char* what) const;

    // One Resampler capture session in flight: the open session WAV every
    // segment of that session is a range into.
    //
    // The length-slicing rework replaced "one file per recorded segment"
    // with "one file per capture SESSION", so an armed node cutting a
    // segment every bar no longer litters the recordings folder with a WAV
    // every couple of seconds. Slicing happens on demand instead, at export
    // and at Convert to Sampler.
    //
    // The writer is FLUSHED after every append. juce::WavAudioFormatWriter
    // implements flush() by rewriting the header and seeking back, so the
    // file stays a valid, readable WAV at all times, which lets a
    // just-recorded segment be decoded straight back out of it through the
    // existing decode path, and stops a crash mid-session from leaving an
    // unusable file behind.
    struct ResamplerCaptureSession
    {
        juce::File file;
        std::unique_ptr<juce::AudioFormatWriter> writer;

        // Absolute index, on the capture processor's own monotonic sample
        // clock (ResamplerCaptureProcessor::getTotalSamplesWritten), that
        // the file's sample 0 corresponds to. Every section's startSeconds
        // is measured against this.
        juce::int64 fileStartAbs = 0;
        juce::int64 writtenUpToAbs = 0;

        double sampleRate = 44100.0;
        int segmentCount = 0;
    };

    std::unordered_map<NodeId, ResamplerCaptureSession> resamplerSessions;

    // Opens a fresh session file for a node whose capture just started, and
    // anchors it at the event's own preRollAbs so a negative Start Offset on
    // the session's first segment has real audio in front of it.
    void beginResamplerSession (NodeId id, ResamplerCaptureProcessor& capture,
                                const ResamplerCaptureProcessor::CaptureEvent& event);

    // Turns one drained Segment event into a ResamplerSection pointing at a
    // range of the node's open session file, persists it, and publishes it as
    // the newly selected, currently-playable section.
    void finishResamplerSegment (NodeId id, const ResamplerCaptureProcessor::CaptureEvent& event);

    // Appends ring audio up to `toAbs` into the node's open session file,
    // flushing afterward. Reports a drain overrun (and skips the range) if
    // the ring already lapped it. No-op with no session open.
    void appendResamplerSessionAudio (NodeId id, ResamplerCaptureProcessor& capture, juce::int64 toAbs);

    // Closes a node's open session file, if any. Called when the session's
    // own SessionEnd event is drained, and defensively whenever the graph is
    // torn down under it (project load/new, node removal, shutdown) so a
    // writer never outlives the processor it was reading from.
    void closeResamplerSession (NodeId id);

    // Reads [startSeconds, startSeconds + durationSeconds) out of a section's
    // session file and writes it to `destination` as a fresh stereo WAV.
    // The "cut when needed" half of the one-file-per-session model, shared
    // by exportResamplerSection() and convertResamplerToSampler(). False
    // (with a message in `errorOut`) for a missing/unreadable source or a
    // destination that cannot be written.
    // `includePreRoll` decides whether the slice keeps the look-back head in
    // front of the segment's start. Export says no: the user asked for the
    // segment, not the segment plus half a second of whatever preceded it.
    // Convert to Sampler says yes, so a negative Start Offset carried across
    // to the Sampler still has audio to reach into.
    bool writeResamplerSectionSlice (const ResamplerSection& section, const juce::File& destination,
                                     bool includePreRoll, juce::String& errorOut);

    // Resampler node design: walks every live NodeKind::Resampler node and
    // drains whatever its capture processor has queued since the last call
    // (ResamplerCaptureProcessor::drainEvents), in order: a SessionStart
    // opens a fresh "Resample N.wav" in recordingsFolderForCurrentProject();
    // a Segment appends the ring audio up to its end, adds a ResamplerSection
    // pointing at a range of that file inside the node's undo transaction,
    // and publishes it as the newly selected, currently-playable section; a
    // SessionEnd closes the file. Called from stop() (so a capture in flight
    // becomes a usable section the instant transport stops) and once per
    // pollAllNodeState() call, the same "drain on a timer AND at stop()"
    // shape as RecorderProcessor's finalizeActiveTake/armAndPrepare split.
    // Returns true if any capture event was drained (a section may have been
    // added), which stop() reports to the frontend. `drainedNodeIds`, when
    // given, receives each Resampler that drained at least one event.
    bool drainResamplerCaptures (std::vector<NodeId>* drainedNodeIds = nullptr);

    // Resampler node design: decodes section `index`'s range ([startSeconds,
    // +durationSeconds), plus whatever preRollSeconds allowance sits in
    // front of it) out of its session file and publishes it to the node's
    // live ResamplerPlaybackProcessor (see
    // ResamplerPlaybackProcessor::setSection). Shared by setResamplerSection(),
    // reloadLiveResamplerNodes(), and drainResamplerCaptures()'s
    // "newly finalized section becomes selected" step. False (logged) for an
    // unknown/wrong-kind node, an out-of-range index, a missing file, or an
    // unreadable one; the live processor is left showing whatever it last
    // had.
    bool decodeAndPublishResamplerSection (NodeId id, int index);

    // Recorder: walks every live, currently-armed NodeKind::Recorder node
    // and calls RecorderProcessor::armAndPrepare() on it (see that method's
    // "idempotent, safe to call repeatedly" contract). Called from play()
    // (so an already-armed node has a fresh take file ready the instant
    // transport starts) and from setParam()'s Recorder-Arm branch (arming
    // while transport is already playing must start recording immediately,
    // not wait for the next play()).
    void prepareArmedRecorderTakes();

    // Recorder: walks every live NodeKind::Recorder node and calls
    // RecorderProcessor::finalizeActiveTake() on it (a safe no-op for a node
    // with nothing in flight). Called from stop() so every in-progress take
    // is flushed/closed the instant transport stops, and from setParam()'s
    // Recorder-Arm branch when a node is disarmed mid-recording - there with
    // `onlyNode` set, so disarming one Recorder never stalls on (or cuts)
    // another that is still armed and recording.
    void finalizeRecorderTakes (std::optional<NodeId> onlyNode = std::nullopt);

    // Mixer record buttons: walks every live Mixer node and, for each input
    // whose "Rec N" param is on and has no take open yet, opens
    // "<mixer> - <input> - Take N.wav" in recordingsFolderForCurrentProject()
    // (MixerProcessor::prepareChannelTake). Called from play(), so every
    // channel armed before Play starts on the same sample, and from
    // setParam()'s Rec branch, so arming mid-playback starts at once.
    void prepareArmedMixerTakes();

    // Mixer record buttons: closes every open channel take on every Mixer
    // (`onlyNode` set: just that one). Called from stop(), and from
    // removeMixerInput() before input indices shift under open takes.
    void finalizeMixerTakes (std::optional<NodeId> onlyNode = std::nullopt);

    // MidiRecorder: prepareArmedRecorderTakes()'s exact counterpart. Walks
    // every live, currently-armed NodeKind::MidiRecorder node and calls
    // MidiRecorderProcessor::armAndPrepare() on it. Called from play() and
    // from setParam()'s MidiRecorder-Arm branch.
    void prepareArmedMidiRecorderTakes();

    // MidiRecorder: finalizeRecorderTakes()'s exact counterpart. Walks every
    // live NodeKind::MidiRecorder node, calls
    // MidiRecorderProcessor::finalizeActiveTake() on it, and auto-commits
    // any resulting notes as that node's live/persisted pattern (see
    // setMidiRecorderNotes()). Called from stop() and from setParam()'s
    // MidiRecorder-Arm branch when a node is disarmed mid-recording.
    // Returns true if any take was committed. `committedNodeIds`, when
    // given, receives each node whose take was committed. A disarm passes
    // `onlyNode`, finalizeRecorderTakes' own reason: disarming one MIDI
    // Recorder used to finalize every other one still recording too, each
    // after a 250 ms timeout, committing a cut-short take and dropping the
    // rest of it.
    bool finalizeMidiRecorderTakes (std::vector<NodeId>* committedNodeIds = nullptr,
                                    std::optional<NodeId> onlyNode = std::nullopt);

    // M-MIDI.9: per-mapping runtime state for applyMidiMappingValue's
    // pickup/scale takeover modes, keyed by MidiMappingId, not
    // (targetNodeId, targetParamId), same "more than one mapping can target
    // one param" reasoning as MidiMapping::id. Lives here, not on MidiMapping
    // itself (unlike relativeAccumulated, which MidiMappingManager owns
    // because computing it needs no ParamDescriptor): pickup/scale both need
    // to compare against the target's actual live value every message, which
    // only this class (via graphModel) can read. Entries for a since-removed
    // mapping are pruned by syncMidiModulationRoutes (called on every
    // mappingsChanged, so it always has the current authoritative id set).
    struct MidiTakeoverState
    {
        // Pickup: true once the hardware's incoming value has crossed (or
        // landed within one MIDI step of) the target's live value at least
        // once since the last desync. See applyMidiMappingValue for the
        // exact crossing test.
        bool pickedUp = false;
        bool hasLastRawFraction = false;
        float lastRawFraction = 0.0f;

        // Scale: the piecewise-linear anchor point (hardware fraction,
        // target fraction) captured the instant this mode last (re)engaged.
        // See applyMidiMappingValue for the formula.
        bool hasScaleAnchor = false;
        float scaleAnchorRawFraction = 0.0f;
        float scaleAnchorTargetFraction = 0.0f;

        // Shared by both modes: the normalized fraction THIS mapping last
        // wrote to the target, used to detect an external desync (automation,
        // undo, another mapping, a mouse drag). Not meaningful (and not
        // read) for jump mode.
        bool hasLastAppliedFraction = false;
        float lastAppliedFraction = 0.0f;
    };
    std::unordered_map<MidiMappingId, MidiTakeoverState> midiTakeoverState;

    // M-MIDI.9: the pickup/scale arithmetic behind applyMidiMappingValue. A
    // private static method rather than a free function in the .cpp's
    // anonymous namespace only because it needs to name MidiTakeoverState,
    // which is private to this class. nullopt means "ignore this message
    // outright" (pickup, not yet caught up). See applyMidiMappingValue for
    // the full mode-by-mode behavior.
    [[nodiscard]] static std::optional<float> resolveMidiTakeoverFraction (
        MidiTakeoverMode mode, MidiTakeoverState& state, float currentLiveFraction, float incomingFraction);

    // Node grouping: setParam()'s mirror-persistence step (see its comment)
    // only ever walked one hop, correct for a single Group, but a mirror
    // re-exposed onto a further outer Group (setGroupParamExposed's
    // documented "re-expose a mirror" case) is two hops from the real
    // member, and the real member's persisted value was never reached.
    // GraphModel::setParam's redirect/forward-sync resolves the full chain
    // in memory regardless of depth (it recurses into itself); these two
    // mirror that recursion for persistence instead of stopping after one
    // hop. Deliberately two separate one-directional walks: persistSourceChain
    // only follows groupExposedFromNode (a mirror's link toward the real
    // value), persistMirrorChain only follows exposedToGroup (a real/mirror
    // param's link toward an outer mirror of itself). A single param can
    // carry both flags at once (a re-exposed mirror), so keeping each walk
    // one-directional avoids the two functions bouncing straight back to
    // whichever node called them.
    // Un-exposing a Group param, GraphModel half. (id, paramId)'s mirror on
    // id's parent Group goes, and so does every mirror it was re-exposed
    // through on Groups further out, outermost first while each still
    // resolves, so no outer Group keeps a dead mirror. The ProjectState
    // half of each removal is returned, in order, for
    // persistGroupUnexposes to replay inside whichever transaction the
    // caller wants.
    struct GroupUnexpose
    {
        NodeId groupId = invalidNodeId;
        ParamDescriptor mirror;               // as it was before removal
        NodeId sourceNodeId = invalidNodeId;
        uint32_t sourceParamId = 0;
        std::vector<EdgeId> mirrorPortEdges;  // edges that fed the mirror's own Control In
    };
    [[nodiscard]] std::vector<GroupUnexpose> unexposeGroupParamChain (NodeId id, uint32_t paramId);
    // `openTransaction`: the first write opens a new undo transaction and
    // the rest fold into it; false folds everything into the open one.
    void persistGroupUnexposes (const std::vector<GroupUnexpose>& removals, bool openTransaction);

    void persistGroupExposedSourceChain (NodeId id, uint32_t paramId);
    void persistGroupExposedMirrorChain (NodeId id, uint32_t paramId);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProjectController)
};

} // namespace loom
