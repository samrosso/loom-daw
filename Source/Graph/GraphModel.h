#pragma once

#include "GraphTypes.h"
#include "GraphModelTypes.h"
#include "ModulationRouter.h"
#include "TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace loom
{

class LoomProcessorGraph;   // Render/LoomProcessorGraph.h, see `graph` DESIGN NOTE.
class LevelTapProcessor;
class ScaleFitProcessor;
struct ScaleFitSideInputs;
class DrumSynthProcessor;
class MidiSplitterProcessor;
class MidiReleaseProcessor;
class MidiStateTracker;
using MidiHeldNotes = MidiStateTracker;

/**
    Metadata and validation layer owning a juce::AudioProcessorGraph.
    Every mutator also drives the live graph.
    Kinds without a live processor are metadata only.

    FeedbackDelay is one logical node, two live nodes.
    connect() rejects cycles without one, using Tarjan.
    Plugin processors are built by PluginHost, not here.
    Their paramId indexes AudioProcessor::getParameters().
    Independent of ValueTree, see ProjectState's DESIGN NOTE.
*/
class GraphModel
{
public:
    GraphModel();
    ~GraphModel();

    // --- Node management ---
    // The caller supplies descriptor.id; only edge ids are generated.
    // So the returned id isn't [[nodiscard]].
    NodeId addNode (NodeDescriptor descriptor);

    // Adds an externally built plugin, taking ownership.
    // Null `instance` records a descriptor with no processor.
    NodeId addPluginNode (NodeDescriptor descriptor, std::unique_ptr<juce::AudioPluginInstance> instance);

    // Swaps the processor, keeping descriptor and edges.
    // Used for crash restart. Safe while audio runs.
    // No-op if `id` isn't live. `instance` may be null.
    void replaceLiveProcessor (NodeId id, std::unique_ptr<juce::AudioPluginInstance> instance);

    void removeNode (NodeId id);

    // --- Edge management ---
    // Returns invalidEdgeId and logs on invalid connections.
    // Deliberately doesn't throw, so drag handling stays simple.
    [[nodiscard]] EdgeId connect (NodeId from, PortId fromPort, NodeId to, PortId toPort);
    void disconnect (EdgeId id);

    // Re-inserts an edge under a given id, validated as connect().
    // Exact ids avoid React Flow remounts after undo.
    // Advances the id counter past `id`.
    // `amount`/`unipolar` restore Control edge modulation settings.
    bool restoreEdge (EdgeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount = 0.0f,
                       bool unipolar = false, bool skipCycleCheck = false);

    // One Tarjan pass disconnecting illegal-loop non-Control edges.
    // Call once after a restoreEdge(skipCycleCheck) batch.
    void rejectIllegalCyclesAfterBatchRestore();

    // Rewires edges touching `nodeIds`, republishing Control routes.
    // Needed when partial undo rebuilds group boundary nodes.
    void rewireEdgesTouching (const std::unordered_set<NodeId>& nodeIds);

    using MixerInputGrowth = loom::MixerInputGrowth;

    // Appends a Mixer input with Level and Mute.
    // Input N: port 2N-1, Level N, Mute muteParamBase+N.
    // The live bus is fixed at maximum, never renegotiated.
    // nullopt for unknown/non-Mixer nodes or at maxInputs.
    [[nodiscard]] std::optional<MixerInputGrowth> addMixerInput (NodeId id);

    // Removes input `portId`. Mixer ids are positional.
    // So later inputs renumber, with edges re-pointed.
    // This full renumbering was the user's chosen design.
    // False for bad ids or at minInputs.
    [[nodiscard]] bool removeMixerInput (NodeId id, PortId portId);

    // MidiSwitch input ids are permanent, never renumbered.
    // The hidden node and Rotation/Weights reference them.
    // New inputs take the lowest free id.
    // Removal only renumbers display names.
    // Ids may collide with MIDI Out; direction disambiguates.

    // Adds an input with its hidden live node.
    // Safe while the graph runs. Republishes the schedule.
    // nullopt for bad node or at maxInputs.
    [[nodiscard]] std::optional<PortDescriptor> addMidiSwitchInput (NodeId id);

    // Removes an input, its edges and hidden node.
    // Also prunes Rotation/Weights: stale entries could resolve there.
    // False for bad ids or at minInputs.
    [[nodiscard]] bool removeMidiSwitchInput (NodeId id, PortId portId);

    // AudioSwitch inputs: same stable-id contract as MidiSwitch.
    // No hidden node: just ports plus schedule republish.
    // nullopt/false for bad ids or at the cap/floor.
    [[nodiscard]] std::optional<PortDescriptor> addAudioSwitchInput (NodeId id);
    [[nodiscard]] bool removeAudioSwitchInput (NodeId id, PortId portId);

    using MacroKnobGrowth = loom::MacroKnobGrowth;

    // Appends a Macro knob: Control Out port plus param.
    // Wires its router cell into MacroProcessor.
    // nullopt for bad node or at maxKnobs.
    [[nodiscard]] std::optional<MacroKnobGrowth> addMacroKnob (NodeId id);

    // Removes knob `knobIndex`, 1-based, with its edges.
    // False for bad ids or the last knob.
    [[nodiscard]] bool removeMacroKnob (NodeId id, int knobIndex);

    // Renames the knob's param and port together.
    [[nodiscard]] bool renameMacroKnob (NodeId id, int knobIndex, juce::String name);

    // Renames the Macro node. Ignores other nodes.
    void setMacroName (NodeId id, juce::String name);

    // Appends Math input N+1: param and port share id.
    [[nodiscard]] bool addMathInput (NodeId id);

    // Drops only the highest input, so nothing renumbers.
    [[nodiscard]] bool removeMathInput (NodeId id);

    // Number of In params `desc` declares.
    [[nodiscard]] static int mathInputCount (const NodeDescriptor& desc) noexcept;

    // Appends MIDI Out N+1 with params and hidden node.
    [[nodiscard]] bool addMidiSplitterOutput (NodeId id);

    // Drops one output. Outputs are positional.
    // Later ones shift down, with edges rewired.
    // False for bad ids or at minOutputs.
    [[nodiscard]] bool removeMidiSplitterOutput (NodeId id, PortId portId);

    // Undo: takes target's ports, params and buttons in place.
    // The processor stays. Edges on dropped ports go.
    // Audio Loop slots resize; setTracks fills them after.
    bool reshapeNode (NodeId id, const NodeDescriptor& target);

    // Hidden node id of one MIDI Out. Public for tests.
    static juce::AudioProcessorGraph::NodeID toMidiSplitterOutputGraphNodeId (NodeId id, PortId outputPortId) noexcept;

    using ButtonMacroButtonGrowth = loom::ButtonMacroButtonGrowth;

    // Appends a button: ports plus hidden live node.
    // Button ids are permanent; lowest free id reused.
    // nullopt for bad node or at maxButtons.
    [[nodiscard]] std::optional<ButtonMacroButtonGrowth> addButtonMacroButton (NodeId id);

    // Removes a button, its edges and hidden node.
    // False for bad ids or the last button.
    // Survivors are never renumbered.
    [[nodiscard]] bool removeButtonMacroButton (NodeId id, uint32_t buttonId);

    // Renames the button and its Control Out port.
    // The Midi Out port keeps its "(MIDI)" name.
    [[nodiscard]] bool renameButtonMacroButton (NodeId id, uint32_t buttonId, juce::String name);

    // Writes `down` to the live processor. No param, no undo.
    // Ignores unknown ids, so racing removals never crash.
    void pressButtonMacroButton (NodeId id, uint32_t buttonId, bool down);

    // --- Parameter control ---
    // Clamps to range. Ignores unknown node or param.
    void setParam (NodeId id, uint32_t paramId, float value);

    // Shows or hides a param as macro knob. UI only.
    void setParamExposed (NodeId id, uint32_t paramId, bool exposed);

    // Creates or removes a Control In port for `paramId`.
    // Returns the affected port for ProjectState mirroring.
    // nullopt for unknown, stepped, or redundant calls.
    // Disabling disconnects the port's edge first.
    [[nodiscard]] std::optional<PortDescriptor> setControlTarget (NodeId id, uint32_t paramId, bool enabled);

    // Control edge depth, clamped to [-1, 1].
    void setEdgeAmount (EdgeId id, float amount);

    // O(1) preview: stores amount and writes the live cell.
    // Avoids rebuilding the whole snapshot.
    void previewEdgeAmount (EdgeId id, float amount);

    // Unipolar remaps source [-1,1] to [0,1] before `amount`.
    void setEdgeUnipolar (EdgeId id, bool unipolar);

    using MidiModulationRoute = loom::MidiModulationRoute;

    // Replaces MIDI-mapping routes and republishes.
    // Cached and used by every later republish.
    void setMidiModulationRoutes (std::vector<MidiModulationRoute> routes);

    // True if a MIDI mapping targets this param.
    // Such targets have no mappedControlPort.
    // Checking that alone misses their live values.
    [[nodiscard]] bool isMidiModulationTarget (NodeId nodeId, uint32_t paramId) const;

    using AutomationRouteSpec = loom::AutomationRouteSpec;

    // Replaces automation routes and republishes.
    // Params losing a lane return to knob value.
    void setAutomationRoutes (std::vector<AutomationRouteSpec> routes);

    // True if an automation lane drives the param.
    [[nodiscard]] bool isAutomationTarget (NodeId nodeId, uint32_t paramId) const;

    // True if any MIDI or automation route targets the node.
    [[nodiscard]] bool hasRouteTarget (NodeId nodeId) const;

    // Mirrors or removes a member param on its Group.
    // The mirror is never a modulation target.
    // Returns the affected param for ProjectState mirroring.
    // nullopt for unknown, no parent Group, or redundant calls.
    [[nodiscard]] std::optional<ParamDescriptor> setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled);

    // Toggles a plugin's secondary input bus; bus 0 stays.
    // Suspends only this node, then graph.rebuild().
    // False for bad input or a rejected layout.
    // Descriptor untouched: caller re-derives ports via setNodePorts().
    [[nodiscard]] bool setPluginBusEnabled (NodeId id, int busIndex, bool enabled);

    // Appends an AudioLoop track with a real addBus().
    // Port id is 100+N. Reuses setPluginBusEnabled's suspend dance.
    // See AudioLoopProcessor.h's "dynamic buses" DESIGN NOTE.
    // nullopt on refusal, before any descriptor change.
    [[nodiscard]] std::optional<PortDescriptor> addAudioLoopTrack (NodeId id);

    // Removes a track; later tracks renumber and rewire.
    // removeBus() only drops the trailing bus.
    // So the live processor shrinks from the end.
    // False for bad ids or the last track.
    [[nodiscard]] bool removeAudioLoopTrack (NodeId id, PortId trackPortId);

    // Replaces ports and pluginInputBuses wholesale.
    // Edges to vanished ports are unwired and dropped.
    void setNodePorts (NodeId id, std::vector<PortDescriptor> ports, std::vector<PluginBusDescriptor> buses);

    // Ignores unknown nodes, e.g. deleted mid-drag.
    void setNodePosition (NodeId id, juce::Point<float> position);

    // Overview membership. UI metadata only.
    void setNodeInOverview (NodeId id, bool inOverview);

    // Plugin nodes only. Updates descriptor and renderer flag.
    void setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly);

    // --- Subgraph freeze, see ProjectController::freezeNode ---------------
    //
    // The target plus upstream nodes feeding only the set.
    // Follows all edge kinds, Group boundaries and Tunnels.
    // Empty for unknown targets.
    [[nodiscard]] std::vector<NodeId> computeFreezeSet (NodeId target) const;

    // Graph node and channel span of target's Audio Outs.
    // nullopt if none, or spanning several graph nodes.
    // requireLive also needs a live processor, for renders.
    // Players skip it, so missing plugins still play.
    using FreezeSource = loom::FreezeSource;
    [[nodiscard]] std::optional<FreezeSource> getFreezeSource (NodeId target, bool requireLive = true) const;

    // Latency at freeze source output, including input paths.
    [[nodiscard]] int getFreezeSourceLatency (NodeId target) const;

    // Graph nodes behind target's MIDI Outs, each once.
    // Several MIDI Outs replay as one merged stream.
    [[nodiscard]] std::vector<juce::AudioProcessorGraph::NodeID> getFreezeMidiSources (NodeId target) const;

    // One router cell per Control Out, in port order.
    // Null without a source. Message thread; may create cells.
    [[nodiscard]] std::vector<SourceValueBlock*> getFreezeControlCells (NodeId target);

    // Writes frozenBy and suspends or resumes the processor.
    void setNodeFrozenBy (NodeId id, NodeId frozenBy);
    void setFreezeInfo (NodeId target, const juce::String& file, double startBeats, double lengthBeats,
                        int startBar, int bars);

    // Installs a stand-in and rewires outgoing edges.
    // nullptr removes it and restores the real source.
    void setFreezePlayer (NodeId target, std::unique_ptr<juce::AudioProcessor> player);
    [[nodiscard]] bool hasFreezePlayer (NodeId target) const;

    // Hidden helper nodes of `id`, decoded from id spaces.
    // So new helpers are covered too.
    // Never includes the freeze player.
    [[nodiscard]] std::vector<juce::AudioProcessor*> getHelperProcessors (NodeId id) const;

    // Temporary capture sink for a freeze render.
    // Ptr keeps it alive if undo clears the graph.
    juce::AudioProcessorGraph::Node::Ptr addFreezeCapture (NodeId target, std::unique_ptr<juce::AudioProcessor> capture);
    void removeFreezeCapture();

    // Hidden freeze player ids, bit 26.
    // The render capture takes NodeId 0's slot.
    static juce::AudioProcessorGraph::NodeID toFreezePlayerGraphNodeId (NodeId id) noexcept;
    static juce::AudioProcessorGraph::NodeID freezeCaptureGraphNodeId() noexcept;

    // Overview canvas counterpart of setNodePosition.
    void setOverviewNodePosition (NodeId id, juce::Point<float> position);

    // Reparents `id`; invalidNodeId means root. Descriptor only.
    // Group boundaries are resolved at wire time.
    void setNodeParentGroup (NodeId id, NodeId parentGroupId);

    // Renames a Group. Ignores other nodes.
    void setGroupName (NodeId id, juce::String name);

    // Renames any node's display name.
    void renameNode (NodeId id, juce::String name);

    // Node accent colour, a hex string. Empty clears.
    // Not validated; the frontend owns its meaning.
    void setNodeColor (NodeId id, juce::String color);

    // Sets NodeDescriptor::editorView, opaque here.
    void setEditorView (NodeId id, juce::String view);

    // Updates the pattern and pushes it live.
    void setPianoRollPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // Replaces CC, bend and mod lanes.
    // Removed mod lanes lose ports and edges.
    // True if ports changed. `lanes` must be sanitized.
    bool setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes);

    // Sequencer counterpart of setPianoRollPattern.
    void setSequencerPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // DrumPattern counterpart. Callers validate hits first.
    void setDrumPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // Descriptor only: MidiRecorder never plays this pattern.
    void setMidiRecorderPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats);

    // Updates the schedule and pushes it live.
    void setMidiSwitchState (NodeId id, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             std::vector<MidiSwitchRotationStep> rotation,
                             std::vector<MidiSwitchInputWeight> weights);

    // AudioSwitch counterpart of setMidiSwitchState.
    void setAudioSwitchState (NodeId id, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              std::vector<AudioSwitchRotationStep> rotation,
                              std::vector<AudioSwitchInputWeight> weights);

    // Sets the drawn curve and pushes it live.
    // Ignores empty `points`.
    void setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points);

    // Oscillator Custom waveform; the processor re-renders wavetables.
    // Ignores empty `points`.
    void setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points);

    // Saturation Custom curve. Ignores fewer than 2 points.
    void setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points);

    // Queues a manual switch for the next grid boundary.
    void queueMidiSwitchInput (NodeId id, PortId inputPort);

    // AudioSwitch counterpart; immediate in Trigger mode.
    void queueAudioSwitchInput (NodeId id, PortId inputPort);

    // Descriptor only; ProjectController pushes the decoded audio.
    void setSamplerSample (NodeId id, juce::String path, juce::String fileName);

    // Replaces pads and renames pad params and ports.
    // Audio and port changes happen elsewhere.
    void setDrumKitPads (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads);

    // Descriptor only; ProjectController pushes audio live.
    void setResamplerSections (NodeId id, std::vector<ResamplerSection> sections, int selectedSection);

    // Descriptor only; ProjectController opens the real MidiInput.
    void setPianoInputDevice (NodeId id, juce::String identifier, juce::String deviceName);

    // Same for MIDI Output's hardware device.
    void setMidiOutputDevice (NodeId id, juce::String identifier, juce::String deviceName);

    // Descriptor only; ProjectController publishes the resolved snapshot.
    void setAudioLoopTracks (NodeId id, std::vector<AudioLoopTrackDescriptor> tracks, double loopLengthBeats);

    // Grows a rebuilt processor's buses to match descriptor.
    // Only AudioLoop needs this after load or undo.
    // Call before publishing clip data.
    void reconcileAudioLoopTrackBuses (NodeId id);

    // Sets annotation text on a Note.
    void setNoteText (NodeId id, juce::String text);

    // Moves a tunnel to `channel` with port `kind`.
    // Cables on a kind change are dropped.
    // False for bad nodes or an illegal cycle.
    // Callers keep a channel's kind uniform.
    bool setTunnel (NodeId id, juce::String channel, PortKind kind);

    // Would this move close an illegal cycle?
    // Lets batch moves check before changing anything.
    [[nodiscard]] bool tunnelChannelWouldCreateCycle (NodeId id, const juce::String& channel) const;

    // Note font size [8, 48] and colour, together.
    void setNoteStyle (NodeId id, int fontSize, juce::String color);

    // Note box, clamped to [120, 2000].
    // Never trust the bridge caller.
    void setNoteSize (NodeId id, float width, float height);

    // Meter box, clamped to [120, 2000].
    void setMeterSize (NodeId id, float width, float height);

    // Clamped to [240, 4000] x [190, 4000].
    // Matches PianoRollNode.tsx's NodeResizer.
    void setPianoRollSize (NodeId id, float width, float height);

    // Note grid scroll in pixels, floored at 0.
    void setPianoRollScroll (NodeId id, float x, float y);

    // Undo delta: copies every display-only field at once.
    // Copied unclamped, since setters already clamped them.
    void restoreDisplayState (NodeId id, const NodeDescriptor& source);

    // --- Query ---
    [[nodiscard]] bool containsNode (NodeId id) const;
    [[nodiscard]] bool containsEdge (EdgeId id) const;
    [[nodiscard]] const NodeDescriptor* getNodeDescriptor (NodeId id) const;
    [[nodiscard]] const Edge* getEdge (EdgeId id) const;

    // Live processor, or null. Message thread.
    // Resampler returns its capture half.
    [[nodiscard]] juce::AudioProcessor* getLiveProcessor (NodeId id) const noexcept;

    // Resampler's playback half, or null.
    [[nodiscard]] juce::AudioProcessor* getResamplerPlaybackProcessor (NodeId id) const noexcept;
    [[nodiscard]] const std::unordered_map<NodeId, NodeDescriptor>& getAllNodes() const noexcept { return descriptors; }
    [[nodiscard]] const std::unordered_map<EdgeId, Edge>& getAllEdges() const noexcept { return edges; }

    // Edge tap level. 0 for edges without taps.
    [[nodiscard]] float getEdgeLevel (EdgeId id) const noexcept;

    // RMS variant, see LevelTapProcessor.
    [[nodiscard]] float getEdgeRmsLevel (EdgeId id) const noexcept;

    // Per-channel RMS, for stereo Signal Field rendering.
    [[nodiscard]] float getEdgeRmsLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgeRmsRight (EdgeId id) const noexcept;

    // Per-channel peak, Audio edges only.
    [[nodiscard]] float getEdgePeakLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgePeakRight (EdgeId id) const noexcept;

    // Nonzero only for edges feeding an Output node.
    [[nodiscard]] float getEdgeTruePeakLeft (EdgeId id) const noexcept;
    [[nodiscard]] float getEdgeTruePeakRight (EdgeId id) const noexcept;

    // Monotonic clip-block counter per edge.
    [[nodiscard]] uint32_t getEdgeClipCount (EdgeId id) const noexcept;

    // Dominant-frequency estimate [0, 1], Audio edges only.
    [[nodiscard]] float getEdgeDominantTone (EdgeId id) const noexcept;

    // MIDI edges: note behind the current flash, or -1.
    [[nodiscard]] int getEdgeMidiNote (EdgeId id) const noexcept;

    // Control edges: live modulation contribution, unitless fraction.
    [[nodiscard]] float getEdgeControlValue (EdgeId id) const noexcept;

    // Removes everything and resets ids.
    // `keepLiveNodeIds` plugins keep their prepared processor, disconnected.
    // addNode() and restoreEdge() later reattach them.
    // So undo needn't reload unchanged plugins.
    void clear (const std::unordered_set<NodeId>& keepLiveNodeIds = {});

    // Removes finished or timed-out MidiReleaseProcessors.
    // Message thread, called every poll tick.
    void retireFinishedMidiReleases();

    // Release nodes still in the graph. For tests.
    [[nodiscard]] int getPendingMidiReleaseCount() const noexcept { return (int) midiReleases.size(); }

    // Release ids use bit 25, so rewires never collide.
    static juce::AudioProcessorGraph::NodeID toMidiReleaseGraphNodeId (uint32_t serial) noexcept;

    // Non-const so LoomAudioEngine can drive processBlock().
    [[nodiscard]] LoomProcessorGraph& getAudioProcessorGraph() noexcept { return graph; }
    [[nodiscard]] const LoomProcessorGraph& getAudioProcessorGraph() const noexcept { return graph; }

    // Defers plan rebuilds until scope exit. Nestable.
    // A project load then builds one plan.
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

    // The graph's rolled-up latency, always current.
    [[nodiscard]] int getTotalLatencySamples() const noexcept;

    // Longest audio-path latency arriving at `id`'s inputs.
    // Not total latency: that's often another branch.
    // Cuts back edges, else loops multiply latency.
    // Used by Resampler's Auto start offset.
    [[nodiscard]] int getUpstreamAudioLatencySamples (NodeId id) const;

    // Re-syncs reported latency, rebuilding the graph if changed.
    // True if a lane drives a latency param here.
    [[nodiscard]] bool hasLatencyAutomation (NodeId id) const;

    // No-op for kinds without the syncLatency hook.
    void syncNodeLatency (NodeId id);

    // Tempo and position source, the graph's playhead.
    [[nodiscard]] TransportState& getTransportState() noexcept { return transport; }
    [[nodiscard]] const TransportState& getTransportState() const noexcept { return transport; }

    // LoomAudioEngine calls deliverBlock() after graph.processBlock().
    [[nodiscard]] ModulationRouter& getModulationRouter() noexcept { return router; }
    // Const overload for read-only polls.
    [[nodiscard]] const ModulationRouter& getModulationRouter() const noexcept { return router; }

private:
    // Every mutation rebuilds the render plan before returning.
    //
    // DESIGN NOTE: a pointer, so this header forward-declares.
    // Including the renderer would hit about 85 units.
    std::unique_ptr<LoomProcessorGraph> graphOwner;
    LoomProcessorGraph& graph;
    TransportState transport;
    ModulationRouter router;

    std::unordered_map<NodeId, NodeDescriptor> descriptors;
    std::unordered_map<EdgeId, Edge> edges;
    EdgeId nextEdgeId = 1;

    // MIDI routes read by every republishModulationRoutes().
    std::vector<MidiModulationRoute> midiModulationRoutes;

    // Arrangement automation: see setAutomationRoutes.
    std::vector<AutomationRouteSpec> automationRoutes;
    std::vector<AutomationRouteSpec> releasedAutomationTargets;

    // Rebuilt by the route setters.
    std::set<std::pair<NodeId, uint32_t>> midiTargetKeys;
    std::set<std::pair<NodeId, uint32_t>> automationTargetKeys;

    // Modulated param keys -> quality mode.
    // Diffed to call setParamModulated on changes.
    // 1 is Low smoothing, 2 High per-sample.
    std::map<std::pair<NodeId, uint32_t>, int> modulatedParams;

    // Route-touched nodes, as renderer family keys.
    std::unordered_set<std::uint32_t> routeSubBlockNodes;

    // One level tap per wired Audio/MIDI edge.
    // Non-owning: the graph owns them.
    std::unordered_map<EdgeId, LevelTapProcessor*> edgeTaps;

    // Release nodes still in the graph.
    struct PendingMidiRelease
    {
        juce::AudioProcessorGraph::NodeID graphId;
        MidiReleaseProcessor* processor;   // owned by the graph.
        juce::uint32 startedMs;
    };
    std::vector<PendingMidiRelease> midiReleases;
    uint32_t nextMidiReleaseSerial = 1;

    // Live hidden Tunnel links and the kind wired.
    // The kind is needed to remove them.
    std::map<std::pair<NodeId, NodeId>, PortKind> liveTunnelLinks;

    // Freeze source graph uid -> frozen target.
    std::unordered_map<uint32_t, NodeId> freezePlayerSources;

    // Suspends or resumes by frozen state, helpers included.
    // Call wherever a processor is created or recreated.
    void applyFrozenSuspension (NodeId id);

    // FeedbackDelay caps render passes at its loop length.
    void refreshMaxPassLength();

    // Marks nodes that must render per Modulation block.
    // Route endpoints, plus every FeedbackDelay.
    // See ParallelGraphRenderer's DESIGN NOTE.
    void refreshSubBlockFamilies();

    // Owning NodeId for hidden helpers, else the uid.
    // 0 for taps, MIDI releases and freeze capture.
    static std::uint32_t familyOfGraphUid (std::uint32_t uid) noexcept;

    // Removes target's player, no rewiring. For removeNode.
    void dropFreezePlayer (NodeId target);

    // Wires same-channel Audio/MIDI Tunnel Ins to Outs.
    // Control channels get no connection.
    // Call after any tunnel change.
    void syncTunnelLinks();
    void wireTunnelLink (NodeId inId, NodeId outId, PortKind kind);
    void unwireTunnelLink (NodeId inId, NodeId outId, PortKind kind);

    static juce::AudioProcessorGraph::NodeID toGraphNodeId (NodeId id) noexcept;

    // FeedbackDelay capture half id. Reserves bit 31.
    static juce::AudioProcessorGraph::NodeID toFeedbackDelayCaptureGraphNodeId (NodeId id) noexcept;

    // Resampler playback half id, bit 27.
    // Playback needs it: capture only has Audio In.
    static juce::AudioProcessorGraph::NodeID toResamplerPlaybackGraphNodeId (NodeId id) noexcept;


    // Edge level tap id, bit 30.
    static juce::AudioProcessorGraph::NodeID toEdgeTapGraphNodeId (EdgeId id) noexcept;

    // MidiSwitch input node id, bit 29 plus port.
    static juce::AudioProcessorGraph::NodeID toMidiSwitchInputGraphNodeId (NodeId id, PortId inputPortId) noexcept;

    // ScaleFit side input id, MidiSwitch packing.
    static juce::AudioProcessorGraph::NodeID toScaleFitSideInputGraphNodeId (NodeId id, PortId inputPortId) noexcept;

    // Button node id, bit 28 plus button id.
    // 5 low bits: 4 would wrap id 16.
    static juce::AudioProcessorGraph::NodeID toButtonMacroButtonGraphNodeId (NodeId id, uint32_t buttonId) noexcept;

    // Group I/O MIDI port node: bits 29 and 28 both set.
    // 20 bits node id, 8 bits port id.
    static juce::AudioProcessorGraph::NodeID toGroupMidiPortGraphNodeId (NodeId id, PortId portId) noexcept;

    // One MIDI pin per graph node would merge ports.
    // Each Group I/O MIDI port gets its own pass-through.
    [[nodiscard]] static bool hasGroupMidiPortNode (const NodeDescriptor& desc, const PortDescriptor& port) noexcept;
    void syncGroupMidiPortNodes (NodeId id, const std::vector<PortDescriptor>& oldPorts);

    void addLiveNode (const NodeDescriptor& descriptor);
    void addLiveFeedbackDelayNode (NodeId id);

    // One hidden side-input node per Key/Chord port.
    // Each gets an ordering connection into the main node.
    void addLiveScaleFitSideInputs (const NodeDescriptor& descriptor, const std::shared_ptr<ScaleFitSideInputs>& sideInputs);

    // Drum Synth's Choke In, the same hidden-node shape.
    void addLiveDrumSynthChokeInput (NodeId id, DrumSynthProcessor& synth);

    // One hidden output node per MIDI Out port.
    // Eventless ordering connections make them render after.
    // Also sets the main processor's output count.
    void addLiveMidiSplitterOutput (NodeId id, PortId outputPortId, MidiSplitterProcessor& splitter);

    // DESIGN NOTE: no ordering connection between the halves.
    // They never exchange data within one block.
    // Do not "fix" this by adding one.
    void addLiveResamplerNode (NodeId id);

    // Input nodes plus one output node, sharing state.
    // No graph wiring needed, see MidiSwitchProcessor.h.
    void addLiveMidiSwitchNode (const NodeDescriptor& descriptor);

    // One processor per button, each with its cell.
    void addLiveButtonMacroNode (const NodeDescriptor& descriptor);

    // Republishes the whole schedule after input changes.
    // No-op if `id` isn't a live MidiSwitch.
    void republishMidiSwitchSchedule (NodeId id);

    // AudioSwitch counterpart of republishMidiSwitchSchedule.
    void republishAudioSwitchSchedule (NodeId id);

    // Existing tap or a new one.
    // Only unwireLiveConnection/removeNode destroy it.
    LevelTapProcessor* ensureEdgeTap (EdgeId edgeId, PortKind kind, int numChannels, bool truePeakEnabled);

    // Releases held notes on `receiver` as an edge goes.
    // Call in the same step that removes the tap.
    void startMidiRelease (std::shared_ptr<const MidiHeldNotes> held, juce::AudioProcessorGraph::NodeID receiver);

    // startMidiRelease for a live MIDI edge teardown.
    void releaseMidiEdgeReceiver (const Edge& edge);

    // `edge`'s receiver after wireLiveConnection's redirects.
    [[nodiscard]] std::optional<juce::AudioProcessorGraph::NodeID> liveReceiverOf (const Edge& edge) const;

    // What wireLiveConnection resolves an endpoint to.
    // `direction` returned is the resolved port's own.
    // Group redirects flip it; use it for channel ranges.
    struct ResolvedEndpoint
    {
        juce::AudioProcessorGraph::NodeID graphNodeId;
        const NodeDescriptor* descriptor = nullptr;
        PortId portId = 0;
        PortDirection direction = PortDirection::Out;
    };

    [[nodiscard]] std::optional<ResolvedEndpoint> resolveLiveEndpoint (NodeId nodeId, PortId portId,
                                                                        PortDirection direction) const;

    // Control counterpart of resolveLiveEndpoint.
    // Follows Group mirrors and boundary ports to real params.
    // nullopt for dead ends, which drop the route.
    // Targets check exposed-param mirrors, then boundary ports.
    // Sources only check boundary ports.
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

    // Every real source feeding Control port `fromPort`.
    // Tunnels expand to all their feeders; fan-in sums.
    // Group ports chase inner edges. `visiting` breaks loops.
    void collectModulationSources (NodeId nodeId, PortId fromPort,
                                   std::vector<ResolvedModulationSource>& out,
                                   std::vector<NodeId>& visiting) const;

    // Follows nested exposed-param mirrors to the real param.
    // nullopt only for unknown node or param.
    [[nodiscard]] ResolvedModulationTarget resolveModulationTargetParam (NodeId nodeId, uint32_t paramId) const;

    void wireLiveConnection (const Edge& edge);
    void unwireLiveConnection (const Edge& edge);

    // Tells KeyInputNodes whether their key port is wired.
    // Ignores edge `ignoring`. See KeyInputNode's DESIGN NOTE.
    void refreshKeyInputWired (NodeId nodeId, EdgeId ignoring = invalidEdgeId);

    // True if the proposed edge closes an illegal cycle.
    // Shared by connect() and restoreEdge().
    [[nodiscard]] bool wouldCreateInvalidCycle (NodeId from, NodeId to, PortId toPort) const;

    // Rebuilds and republishes the whole route table.
    // Full rebuild is cheap and simpler. Message thread.
    void republishModulationRoutes();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GraphModel)
};

} // namespace loom
