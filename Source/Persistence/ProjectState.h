#pragma once

#include "../Graph/GraphModel.h"

#include <juce_data_structures/juce_data_structures.h>

#include <optional>

namespace loom
{

/**
    ValueTree project state: undo, redo and the saved file.

    DESIGN NOTE: independent from GraphModel.
    Mutators mirror already-validated changes. They validate nothing.
    Call GraphModel first, then mirror on success.
    loadInto() and saveFrom() are the explicit sync points.

    NoTransaction methods join the caller's open undo step.
    Others open their own. Unknown ids are ignored.
*/
class ProjectState
{
public:
    ProjectState();
    ~ProjectState();

    // --- Mutators: mirror an already-decided change into the tree ---
    void addNode (const NodeDescriptor& d);

    // Replaces an existing node in one undo step.
    // joinNodeAdd: see beginUndoStepOrJoinNodeAdd().
    void replaceNode (const NodeDescriptor& d, bool joinNodeAdd = false);

    void removeNode (NodeId id);          // also removes edges referencing it

    void removeNodeNoTransaction (NodeId id);

    void appendNode (const NodeDescriptor& d);

    // `amount` and `unipolar` apply to Control edges only.
    void connect (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort, float amount = 0.0f,
                  bool unipolar = false);
    void disconnect (EdgeId edgeId);

    void connectNoTransaction (EdgeId edgeId, NodeId from, PortId fromPort, NodeId to, PortId toPort,
                                float amount = 0.0f, bool unipolar = false);
    void disconnectNoTransaction (EdgeId edgeId);
    void setParam (NodeId nodeId, uint32_t paramId, float value);
    void setParamExposed (NodeId nodeId, uint32_t paramId, bool exposed);   // M5, §6.2

    // For the other side of a Group-mirrored knob write.
    void setParamNoTransaction (NodeId nodeId, uint32_t paramId, float value);

    void setEdgeAmount (EdgeId edgeId, float amount);

    void setEdgeUnipolar (EdgeId edgeId, bool unipolar);

    // Adds a Control port and maps the param to it.
    void addControlPort (NodeId nodeId, const PortDescriptor& port, uint32_t paramId);

    // Reverses addControlPort(). Disconnect the port's edges first.
    // GraphModel drops them without telling ProjectState.
    void removeControlPort (NodeId nodeId, PortId portId, uint32_t paramId);

    void removeControlPortNoTransaction (NodeId nodeId, PortId portId, uint32_t paramId);

    // Adds a Group mirror param and flags its source.
    void addGroupExposedParam (NodeId groupNodeId, const ParamDescriptor& mirrorParam,
                               NodeId sourceNodeId, uint32_t sourceParamId);

    // Reverses addGroupExposedParam().
    void removeGroupExposedParam (NodeId groupNodeId, uint32_t mirrorParamId,
                                  NodeId sourceNodeId, uint32_t sourceParamId);

    void removeGroupExposedParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId,
                                               NodeId sourceNodeId, uint32_t sourceParamId);

    // Repoints a mirror after its source param was renumbered.
    void setGroupMirrorSourceParamNoTransaction (NodeId groupNodeId, uint32_t mirrorParamId, uint32_t sourceParamId);

    // For a Group mirror following its renamed Macro knob.
    void setParamNameNoTransaction (NodeId nodeId, uint32_t paramId, const juce::String& name);

    void setNodePosition (NodeId nodeId, juce::Point<float> position);

    void setNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position);

    // For callers whose NoTransaction edits may change nothing.
    void beginUndoStep() { beginStep(); }

    // Every step begun between these joins one undo step.
    // Nests. The Control API uses it for transactions.
    void beginStepGroup() { ++stepGroupDepth; }
    void endStepGroup();

    // Joins the latest step if that step is addNode(id).
    // So one Undo reverts a whole catalogue drop.
    // A slow plugin load may land after another edit.
    void beginUndoStepOrJoinNodeAdd (NodeId id);

    // false removes all three Overview properties.
    void setNodeInOverview (NodeId nodeId, bool inOverview);

    // Absent means off.
    void setNodeAudioThreadOnly (NodeId nodeId, bool audioThreadOnly);

    // Writes d's freeze fields onto d.id, removing unset ones.
    void setNodeFreezeNoTransaction (const NodeDescriptor& d);

    void setOverviewNodePosition (NodeId nodeId, juce::Point<float> position);

    void setOverviewNodePositionNoTransaction (NodeId nodeId, juce::Point<float> position);

    // invalidNodeId means root.
    void setNodeParentGroup (NodeId nodeId, NodeId parentGroupId);

    void setGroupName (NodeId nodeId, juce::String name);

    // An empty string clears the color.
    void setNodeColor (NodeId nodeId, juce::String color);

    // An empty `identifier` means None.
    void setPianoInputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName);

    void setMidiOutputDevice (NodeId nodeId, juce::String identifier, juce::String deviceName);

    // Replaces the whole Port and Bus lists.
    void setNodePorts (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                       const std::vector<PluginBusDescriptor>& buses);

    // Replaces Ports and Params together, in one step.
    // Macro knob N uses port and param id N.
    void setNodePortsAndParams (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                const std::vector<ParamDescriptor>& params);

    void setNodePortsAndParamsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                             const std::vector<ParamDescriptor>& params);

    // The same for Ports and ButtonMacroButton entries.
    void setNodePortsAndButtonMacroButtons (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                            const std::vector<ButtonMacroButton>& buttons);

    void setNodePortsNoTransaction (NodeId nodeId, const std::vector<PortDescriptor>& ports,
                                    const std::vector<PluginBusDescriptor>& buses);

    // Not undoable: a save-time snapshot of plugin state.
    void setPluginState (NodeId nodeId, const juce::MemoryBlock& state);

    // A node's full pattern. Kind is checked by callers.
    void setMidiNotes (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats);

    // Replaces the node's <PianoRollLane> children.
    void setPianoRollLanesNoTransaction (NodeId nodeId, const std::vector<PianoRollLane>& lanes);

    void setMidiNotesNoTransaction (NodeId nodeId, const std::vector<MidiNoteDescriptor>& notes, double patternLengthBeats);

    // Replaces Rotation and Weights. Mode and grid are Params.
    // The mode and grid arguments are unused here.
    void setMidiSwitchState (NodeId nodeId, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             const std::vector<MidiSwitchRotationStep>& rotation,
                             const std::vector<MidiSwitchInputWeight>& weights);

    void setCurveLfoPoints (NodeId nodeId, const std::vector<CurveLfoPoint>& points);

    // The Oscillator's Custom waveform shape.
    void setOscillatorWaveform (NodeId nodeId, const std::vector<CurveLfoPoint>& points);

    void setMidiSwitchStateNoTransaction (NodeId nodeId, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                                          const std::vector<MidiSwitchRotationStep>& rotation,
                                          const std::vector<MidiSwitchInputWeight>& weights);

    void setAudioSwitchState (NodeId nodeId, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              const std::vector<AudioSwitchRotationStep>& rotation,
                              const std::vector<AudioSwitchInputWeight>& weights);

    void setAudioSwitchStateNoTransaction (NodeId nodeId, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                                           const std::vector<AudioSwitchRotationStep>& rotation,
                                           const std::vector<AudioSwitchInputWeight>& weights);

    // Replaces the whole track and clip list.
    void setAudioLoopTracks (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks, double loopLengthBeats);

    void setAudioLoopTracksNoTransaction (NodeId nodeId, const std::vector<AudioLoopTrackDescriptor>& tracks,
                                          double loopLengthBeats);

    // Replaces sections and selection. Never call per preview tick.
    void setResamplerSections (NodeId nodeId, const std::vector<ResamplerSection>& sections, int selectedSection);

    // A channel edit touches many tunnels in one step.
    void setTunnelNoTransaction (NodeId nodeId, juce::String channel, const std::vector<PortDescriptor>& ports);

    void setNoteText (NodeId nodeId, juce::String text);

    void setNoteStyle (NodeId nodeId, int fontSize, juce::String color);

    void setNoteSize (NodeId nodeId, float width, float height);

    void setMeterSize (NodeId nodeId, float width, float height);

    void setPianoRollSize (NodeId nodeId, float width, float height);

    // View state: saved, but never an undo step.
    void setPianoRollScroll (NodeId nodeId, float x, float y);

    // View state too. An empty string removes it.
    void setEditorView (NodeId nodeId, const juce::String& view);

    // Project-wide tempo, on the root tree.
    void setTempo (double bpm);
    [[nodiscard]] double getTempo() const;

    // Mirrors MidiMapping with plain types.
    // Persistence/ must not depend on Source/Midi/.
    struct PersistedMidiMapping
    {
        uint32_t id = 0;
        juce::String deviceIdentifier;
        int channel = 0;
        int messageType = 0;
        int number = 0;
        NodeId targetNodeId = invalidNodeId;
        uint32_t targetParamId = 0;

        // targetPortId matters only for switchInput targets.
        int targetKind = 0;
        uint32_t targetPortId = 0;

        float amount = 0.0f;
        bool unipolar = false;

        int takeoverMode = 0;
        bool relative = false;

        bool momentary = false;
    };

    // Replaces all mappings in one undo step.
    // Call on commit only, never per drag tick.
    void setMidiMappings (const std::vector<PersistedMidiMapping>& mappings, bool openUndoStep = true);

    // Rehydrates MidiMappingManager after load, undo or redo.
    [[nodiscard]] std::vector<PersistedMidiMapping> getMidiMappings() const;

    // Mirrors ArrangementState with plain types.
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

    // An empty arrangement removes the child.
    void setArrangement (const PersistedArrangement& arrangement);

    void setArrangementNoTransaction (const PersistedArrangement& arrangement);

    // A tree without an Arrangement child reads back as empty.
    [[nodiscard]] PersistedArrangement getArrangement() const;

    // Live switch: true ignores the arrangement during playback.
    // Saved, never undo-tracked.
    void setArrangementLive (bool live);
    [[nodiscard]] bool getArrangementLive() const;

    // --- Sync with a GraphModel ---
    // Clears `model` and rebuilds it, keeping edge ids.
    // `keepLiveNodeIds` plugins keep their live processor.
    void loadInto (GraphModel& model, const std::unordered_set<NodeId>& keepLiveNodeIds = {}) const;

    // For the structural undo fast path. Reads the tree directly.
    [[nodiscard]] std::optional<NodeDescriptor> getNodeDescriptorFromTree (NodeId nodeId) const;
    // False if the edge is missing or rejected.
    [[nodiscard]] bool restoreEdgeInto (GraphModel& model, EdgeId edgeId) const;
    // Via edgeIndex, which undo() and redo() rebuild.
    [[nodiscard]] std::optional<Edge> getEdgeFromTree (EdgeId edgeId) const;

    // Rewrites the tree from `model`. Not undoable.
    void saveFrom (const GraphModel& model);

    // Empties the tree for New Project. Not undoable.
    void resetToEmpty();

    // --- Undo/redo ---
    void undo();
    void redo();
    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;

    // --- Serialisation ---
    [[nodiscard]] juce::String toXmlString() const;
    // Success replaces the tree and clears undo history.
    [[nodiscard]] bool fromXmlString (const juce::String& xml);

    // Single-node serialisation, for node presets.
    [[nodiscard]] static juce::ValueTree nodeDescriptorToValueTree (const NodeDescriptor& d);
    [[nodiscard]] static NodeDescriptor nodeDescriptorFromValueTree (const juce::ValueTree& vt);

    // Rewrites old params under `root`. Safe to run twice.
    //  - Linear gains become dB.
    //  - Synced LFO and Noise Rate indices become beats.
    //  - Resampler Length choices become beats.
    //  - Delay's "Dry/Wet" becomes "Mix".
    //  - Reverb, Filter, EQ and Envelope gain missing params.
    // Group mirrors are resynced. Preset loaders share this.
    // Returns how many it rewrote.
    static int migrateLegacyParams (juce::ValueTree& root);

    // Converts RetiredSaturation nodes to Saturation, Soft mode.
    // Renumbers old ids in every reference to them.
    // Run after migrateLegacyParams: it converts Output Gain.
    // Returns how many nodes it rewrote.
    static int migrateRetiredSaturationNodes (juce::ValueTree& root);

    // The addMissing methods share migrateLegacyParams' callers.
    // New params take defaults matching the old behavior.
    static int addMissingCurveLfoParams (juce::ValueTree& root);

    static int addMissingAudioSwitchParams (juce::ValueTree& root);

    static int addMissingMidiOutputParams (juce::ValueTree& root);

    static int addMissingPianoInputParams (juce::ValueTree& root);

    static int addMissingSamplerParams (juce::ValueTree& root);

    static int addMissingDrumSynthParams (juce::ValueTree& root);

    // Appends each of params a node of kind lacks.
    static int addMissingParams (juce::ValueTree& root, NodeKind kind, const std::vector<ParamDescriptor>& params);

    // Old Mixers may give a mod port an input's id.
    // Moves the mod port; edges follow by source port kind.
    // Returns how many ports it moved.
    static int repairMixerPortCollisions (juce::ValueTree& root);

    // Arming opens take files, so undo never records it.
    [[nodiscard]] static bool isRecordArmParam (NodeKind kind, uint32_t paramId) noexcept;

    // Brings Meter nodes to the current descriptor.
    // Remaps seven-view saves to five views.
    // Returns how many nodes it changed.
    static int migrateMeterParams (juce::ValueTree& root);

    static int addMissingScaleFitParts (juce::ValueTree& root);

    static int addMissingPianoRollParts (juce::ValueTree& root);

    // Drops mirrors whose source node or param is gone.
    // Their control ports and edges go too.
    // Returns how many mirrors it dropped.
    static int dropDeadGroupMirrors (juce::ValueTree& root);

    // Single-edge serialisation, for group presets.
    [[nodiscard]] static juce::ValueTree edgeToValueTree (const Edge& e);
    [[nodiscard]] static Edge edgeFromValueTree (const juce::ValueTree& vt);

    [[nodiscard]] juce::ValueTree& getTree() noexcept { return tree; }
    [[nodiscard]] const juce::ValueTree& getTree() const noexcept { return tree; }

private:
    juce::ValueTree tree { "LoomProject" };
    juce::UndoManager undoManager;

    // The only caller of beginNewTransaction, for step groups.
    void beginStep (const juce::String& name = {});
    int stepGroupDepth = 0;
    bool stepGroupStarted = false;

    // Id lookup, synced on every insert and removal.
    // Ids are never reused, so stale entries are harmless.
    std::unordered_map<NodeId, juce::ValueTree> nodeIndex;
    std::unordered_map<EdgeId, juce::ValueTree> edgeIndex;

    void clearTree();

    // Call whenever `tree` is replaced wholesale.
    void rebuildIndices();

    // Removes every <Node> child with `id`, scanning the tree.
    // The index cannot see a second child.
    // Duplicates crash the next open with a use-after-free.
    // See GraphModel::addLiveNode().
    void detachNodeChildren (NodeId id);

    // Keeps the last of duplicate-id nodes. Later edits landed there.
    // Returns how many it dropped.
    int dropDuplicateNodeChildren();

    // Adds "Rec N" and Output Level to old Mixers.
    // Not undoable. Returns how many it added.
    int addMissingMixerParams();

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
