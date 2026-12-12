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
    The application-level mutation API for every graph operation.

    Validates via GraphModel, then mirrors into ProjectState.
    Node ids are assigned here, from a monotonic counter.

    Also owns PluginHost, PluginGuiManager and PluginScanner.
    The scanner vets plugins before loading, see §2.1.
*/
class ProjectController
{
public:
    ProjectController();

    // Adds a node of `kind` to GraphModel and ProjectState.
    // parentGroupId is the group being viewed, else root.
    NodeId addNode (NodeKind kind, juce::Point<float> position, NodeId parentGroupId = invalidNodeId);

    // addNode(), but using the kind's "default" preset if any.
    // PluginInstance defaults apply in finishInstantiatePlugin().
    // `presetsRoot` is overridable for tests.
    [[nodiscard]] NodeId addNodeWithDefaultPreset (NodeKind kind, juce::Point<float> position, NodeId parentGroupId,
                                                   double sampleRate, int blockSize,
                                                   juce::File presetsRoot = presetsRootFolder());

    // For a Group, removes all contents, one undo step.
    // ungroupNode() keeps the members instead.
    void removeNode (NodeId id);
    // One undo step for all. Frozen ones stay.
    void removeNodes (const std::vector<NodeId>& ids);

    // Dissolve: bridge from->to and remove `id`, one step.
    // invalidEdgeId, unchanged, if invalid, frozen or refused.
    EdgeId dissolveNode (NodeId id, NodeId from, PortId fromPort, NodeId to, PortId toPort);

    // Renames any node's label. False for unknown ids.
    [[nodiscard]] bool renameNode (NodeId id, juce::String name);

    // Sets accent color; empty clears. False if unknown.
    [[nodiscard]] bool setNodeColor (NodeId id, juce::String color);

    // Tunnel edits drop orphaned cables, one undo step.
    //
    // Moves this tunnel to `channel`, trimmed, creating it.
    // It adopts an existing channel's kind.
    // False for non-tunnels or an illegal cycle.
    [[nodiscard]] bool setTunnelChannel (NodeId id, juce::String channel);

    // Renames the channel for all its tunnels.
    // False if empty or taken, to avoid merging.
    [[nodiscard]] bool renameTunnelChannel (NodeId id, juce::String newName);

    // Retypes the whole channel; cables are lost.
    [[nodiscard]] bool setTunnelKind (NodeId id, PortKind kind);

    // False for unknown or non-Note nodes.
    [[nodiscard]] bool setNoteText (NodeId id, juce::String text);

    // Font size and color. Same contract.
    [[nodiscard]] bool setNoteStyle (NodeId id, int fontSize, juce::String color);

    // Box size. Same contract.
    [[nodiscard]] bool setNoteSize (NodeId id, float width, float height);

    // Box size. Same contract.
    [[nodiscard]] bool setMeterSize (NodeId id, float width, float height);
    // Resets LUFS, LRA and true-peak. Not undoable.
    bool resetMeterLoudness (NodeId id);

    // Box size. Same contract.
    [[nodiscard]] bool setPianoRollSize (NodeId id, float width, float height);

    // View state: no undo, but marks dirty.
    [[nodiscard]] bool setPianoRollScroll (NodeId id, float x, float y);

    // Any kind. View state, like above.
    [[nodiscard]] bool setEditorView (NodeId id, const juce::String& view);

    // invalidEdgeId if GraphModel rejects it.
    EdgeId connectEdge (NodeId from, PortId fromPort, NodeId to, PortId toPort);
    // False if the edge is unknown or freeze-locked.
    bool disconnectEdge (EdgeId id);

    using NodeMove = loom::NodeMove;

    // Splices nodeId into `edgeId`, one undo step.
    // `moves` apply even if the splice is refused.
    // Already-wired legs are reused.
    // nullopt, wiring untouched, if refused or invalid.
    // Returns the input and output leg ids.
    // joinNodeAdd merges into the latest addNode step.
    std::optional<std::pair<EdgeId, EdgeId>> spliceNodeOntoEdge (NodeId nodeId, EdgeId edgeId,
                                                                 PortId inPort, PortId outPort,
                                                                 const std::vector<NodeMove>& moves,
                                                                 bool joinNodeAdd);

    // One undo step. See GraphModel::addMixerInput.
    [[nodiscard]] bool addMixerInput (NodeId id);

    // Removes input `portId` and its edges, renumbering survivors.
    // False if unknown or already at minInputs.
    [[nodiscard]] bool removeMixerInput (NodeId id, PortId portId);

    // Adds one AudioLoop track, one undo step.
    // See GraphModel::addAudioLoopTrack for refusals.
    [[nodiscard]] bool addAudioLoopTrack (NodeId id);

    // Removes a track, renumbering survivors.
    // False if unknown or the last track.
    [[nodiscard]] bool removeAudioLoopTrack (NodeId id, PortId trackPortId);

    // Replaces all tracks and clips, for every edit.
    // Samples are cached by path, never evicted.
    // False if unknown, wrong kind or no processor.
    [[nodiscard]] bool setAudioLoopTracks (NodeId id, const std::vector<AudioLoopTrackDescriptor>& tracks,
                                           double loopLengthBeats);

    // Renames the port only, not Level/Mute params.
    // False for unknown ids or non-Mixers.
    [[nodiscard]] bool renameMixerInput (NodeId id, PortId portId, juce::String name);

    // Mirrors the clamped value, not the raw input.
    void setParam (NodeId id, uint32_t paramId, float value);

    // Arms like setParam(1), but starts next bar.
    // False, unchanged, for other params.
    bool armRecordAtNextBar (NodeId id, uint32_t paramId);

    // Mute switches at next bar. Mixer "Mute N" only.
    bool setMuteAtNextBar (NodeId id, uint32_t paramId, bool muted);

    // Live audio only, no undo transaction.
    // Commit with setParam() when the gesture ends.
    void previewParam (NodeId id, uint32_t paramId, float value);

    // Applies a [0, 1] MIDI value via previewParam().
    // Returns the applied value, nullopt if unresolved.
    // Deliberately linear. Used for STEPPED targets only;
    // continuous ones use updateMidiMappingSourceValue.
    //
    // Relative and momentary mappings always jump.
    // Otherwise takeoverMode applies:
    //   jump: apply every message.
    //   pickup: wait until hardware crosses the target.
    //   scale: line from anchor to a shared extreme.
    // Both reset when something else changes the target.
    std::optional<float> applyMidiMappingValue (const MidiMapping& mapping, float normalizedValue);

    // Publishes `normalizedValue` as bipolar `[-1, 1]`.
    // It goes to the mapping's held cell. Message thread.
    // Delivered next block. Inert without a route.
    //
    // For automation, the CC also counts as touching.
    // invalidNodeId skips that.
    void updateMidiMappingSourceValue (uint32_t mappingId, float normalizedValue,
                                       NodeId targetNodeId = invalidNodeId, uint32_t targetParamId = 0);

    // Rebuilds the MIDI route set when mappings change.
    // republishModulationRoutes() alone validates targets.
    // Also prunes stale midiTakeoverState entries.
    void syncMidiModulationRoutes (const std::vector<MidiMapping>& mappings);

    // Replaces tree mappings, one undo step.
    // Commits only, never live knob previews.
    void persistMidiMappings (const std::vector<MidiMapping>& mappings, bool openUndoStep = true);

    // Inverse of persistMidiMappings, after load/undo/redo.
    [[nodiscard]] std::vector<MidiMapping> loadPersistedMidiMappings() const;

    // Fires when a graph edit rewrote tree mappings.
    void setMidiMappingsRewrittenCallback (std::function<void()> cb) { midiMappingsRewritten = std::move (cb); }

    // --- Plugins, §5 ---
    using PluginLoadResult = loom::PluginLoadResult;

    // Loads the VST3/CLAP at `path` as a node.
    // Caller supplies sampleRate and blockSize.
    // First scans in an isolated child, §2.1 and §7.
    // Failures set result.error and never load here.
    [[nodiscard]] PluginLoadResult loadPlugin (const juce::String& path, double sampleRate, int blockSize,
                                               juce::Point<float> position);

    // Reuses vetting passes from earlier launches.
    // Tests leave this unset.
    void setPluginVettingCache (std::shared_ptr<PluginVettingCache> cache) { pluginScanner.setPersistentVetting (std::move (cache)); }

    // Like loadPlugin(), but runs in a child process.
    // No remote GUI, and no pre-scan needed.
    [[nodiscard]] PluginLoadResult loadPluginSandboxed (const juce::String& path, double sampleRate, int blockSize,
                                                        juce::Point<float> position);

    // Loads a plugin into an existing empty PluginInstance.
    // Unknown or wrong-kind ids return an error.
    // Otherwise same contract as the loaders above.
    [[nodiscard]] PluginLoadResult instantiatePlugin (NodeId id, const juce::String& path, bool sandboxed,
                                                       double sampleRate, int blockSize);

    // Message-thread half of async instantiatePlugin().
    // PluginBridge runs prepareLoadPlugin() on a worker.
    // Re-validates `id`, which may have been deleted.
    // joinNodeAdd folds a catalogue drop into addNode.
    [[nodiscard]] PluginLoadResult finishInstantiatePlugin (NodeId id, const juce::String& path, bool sandboxed,
                                                             double sampleRate, int blockSize,
                                                             PreparedPluginLoad prepared, bool joinNodeAdd = false);

    // Debug: kill node `id`'s child process.
    // No-op unless sandboxed.
    void simulatePluginCrash (NodeId id);

    // True once the sandbox connection is lost.
    // False for anything else.
    [[nodiscard]] bool hasPluginCrashed (NodeId id) const;

    // Relaunches a crashed child and reapplies cached params.
    // Ports and edges are untouched.
    // False leaves the node crashed.
    [[nodiscard]] bool restartPlugin (NodeId id, double sampleRate, int blockSize);

    // Toggles a param's macro knob. Ignores unknown ids.
    void mapParameter (NodeId id, uint32_t paramId, bool exposed);

    // Exposes or hides a member param on its Group.
    // Returns the param, nullopt if rejected.
    [[nodiscard]] std::optional<ParamDescriptor> setGroupParamExposed (NodeId id, uint32_t paramId, bool enabled);

    // Adds or removes a param's Control input port.
    // Disabling disconnects its edge in ProjectState first.
    // Returns the port, nullopt if rejected.
    [[nodiscard]] std::optional<PortDescriptor> setControlTarget (NodeId id, uint32_t paramId, bool enabled);

    // Sets Control edge depth, undoable. Others ignored.
    void setEdgeAmount (EdgeId id, float amount);

    // Drag preview, no undo. Commit with setEdgeAmount().
    void previewEdgeAmount (EdgeId id, float amount);

    // Sets Control edge polarity, undoable. Others ignored.
    void setEdgeUnipolar (EdgeId id, bool unipolar);

    // Toggles a plugin's secondary bus, e.g. sidechain.
    // Re-derives ports, undoable. False if refused:
    // unknown node, bad index, bus 0, rejected layout.
    [[nodiscard]] bool setPluginBusEnabled (NodeId id, int busIndex, bool enabled);

    // --- M10 ---
    // Replaces a PianoRoll's pattern. Others ignored.
    void setPianoRollNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Replaces CC, bend and mod lanes, sanitized.
    // Mod lanes add or remove ports, one undo step.
    bool setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes);

    // Audition notes out now, playing or not.
    // See PianoRollProcessor.h's DESIGN NOTE.
    void previewPianoRollNote (NodeId id, int pitch, float velocity, bool on);
    void releasePianoRollPreviews (NodeId id);

    // Step input: note-ons since last call, held count.
    struct PianoRollInput
    {
        std::vector<std::pair<int, float>> notes;   // pitch, velocity 0..1.
        int held = 0;
    };
    [[nodiscard]] PianoRollInput takePianoRollInputNotes (NodeId id);

    // Merges armed takes, one undo step per node.
    // Overlapped same-pitch notes are replaced.
    // Called on stop and on disarm.
    bool finalizePianoRollTakes (std::vector<NodeId>* committedNodeIds = nullptr,
                                 std::optional<NodeId> onlyNode = std::nullopt);

    // MidiRecorder version, also used after a take.
    // Others ignored.
    void setMidiRecorderNotes (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Imports a MIDI file as the pattern, undoable.
    // False, unchanged, if unreadable or wrong node.
    [[nodiscard]] bool importPianoRollMidi (NodeId id, const juce::File& file);

    // New Piano Roll from a file, one undo step.
    // invalidNodeId if it won't parse; no empty node.
    [[nodiscard]] NodeId createPianoRollFromMidi (const juce::File& file, juce::Point<float> position,
                                                  NodeId parentGroupId);

    // False for non-PianoRoll or a failed write.
    [[nodiscard]] bool exportPianoRollMidi (NodeId id, const juce::File& file) const;

    // Replaces Sequencer steps. Others ignored.
    // Pitch is absolute MIDI, clamped to fixedPitch +/- 36.
    // Returns how many pitches were clamped.
    int setSequencerSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // Sets Rate, rescaling the pattern read fresh.
    // Steps and Decay fractions are kept. One undo step.
    // Ignores bad nodes or indices.
    void setSequencerRate (NodeId id, int newDivisionIndex);

    // Replaces mode, grid, rotation and weights together.
    void setMidiSwitchState (NodeId id, MidiSwitchMode mode, int gridNumerator, int gridDenominator,
                             std::vector<MidiSwitchRotationStep> rotation,
                             std::vector<MidiSwitchInputWeight> weights);

    // Replaces the waveform, sorted by x ascending.
    // Evaluation assumes sorted points. Empty is ignored.
    void setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points);

    // Custom waveform, same contract as setCurveLfoPoints.
    // Also clamps x, y and curve.
    void setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points);

    // Custom transfer curve, one undo step.
    // False for 1 point or too many.
    // Clamps, sorts, pins ends to x = 0 and 1.
    bool setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points);

    // Samples Mode A for the editor's "Copy Mode A".
    // Empty for wrong or missing nodes.
    [[nodiscard]] std::vector<float> getSaturationModeACurve (NodeId id, int count) const;

    // Queues a manual switch for the next grid line.
    // Transient, so no undo or persistence.
    void queueMidiSwitchInput (NodeId id, PortId inputPort);

    // Adds a Midi In, one undo step. Max 8.
    [[nodiscard]] bool addMidiSwitchInput (NodeId id);

    // Removes an input, its edges and references.
    // False if unknown or at minInputs.
    [[nodiscard]] bool removeMidiSwitchInput (NodeId id, PortId portId);

    // AudioSwitch version of setMidiSwitchState.
    void setAudioSwitchState (NodeId id, AudioSwitchMode mode, int gridNumerator, int gridDenominator,
                              std::vector<AudioSwitchRotationStep> rotation,
                              std::vector<AudioSwitchInputWeight> weights);

    // AudioSwitch version of queueMidiSwitchInput.
    void queueAudioSwitchInput (NodeId id, PortId inputPort);

    // AudioSwitch version of addMidiSwitchInput.
    [[nodiscard]] bool addAudioSwitchInput (NodeId id);

    // AudioSwitch version of removeMidiSwitchInput.
    [[nodiscard]] bool removeAudioSwitchInput (NodeId id, PortId portId);

    // Renames a switchable input, undoable.
    // Empty restores "MIDI In N"/"Audio In N".
    // Refuses non-switch nodes and other ports.
    [[nodiscard]] bool renameSwitchInput (NodeId id, PortId portId, juce::String name);

    // Clamped, live and persisted, undoable.
    void setTempo (double bpm);
    [[nodiscard]] double getTempo() const;

    // Deliberately not persisted: session state only.
    void play();
    // True when descriptors or arrangement changed.
    // The frontend refetches only then, avoiding freezes.
    // `changedNodeIds` receives the changed nodes.
    bool stop (std::vector<NodeId>* changedNodeIds = nullptr);

    // pause() is stop() that parks the head.
    // resume() plays from there, else like play().
    // Seeks, second Stops and loads forget it.
    bool pause (std::vector<NodeId>* changedNodeIds = nullptr);
    void resume();
    [[nodiscard]] bool isPlaying() const;

    // Message-thread half of an audio-thread song-end stop.
    // Called when consumeAutoStopped() reports it.
    void handleTransportAutoStopped();

    // Export always renders the arrangement, even in Live.
    // beginSongExportArrangement() doesn't touch saved Live state.
    // restoreTransportSongRegion() restores region and Live.
    void beginSongExportArrangement();
    void restoreTransportSongRegion();

    // --- Subgraph freeze ----------------------------------------------------
    //
    // Renders the target plus its exclusive upstream offline.
    // A player replaces them; members are suspended and locked.
    // Unfreezing is instant. Both are one undo step.
    //
    // Rendering needs the device detached. FreezeBridge runs
    // planFreeze, FreezeRenderer, then commitFreeze.

    using FreezePlan = loom::FreezePlan;

    // Computes set, range and file name.
    // nullopt with `error` if not freezable.
    [[nodiscard]] std::optional<FreezePlan> planFreeze (NodeId target, int startBar, int bars, juce::String& error) const;

    // One undo step. False if graph changed mid-render.
    bool commitFreeze (const FreezePlan& plan, juce::String& error);

    // One undo step. False for non-targets.
    bool unfreezeNode (NodeId target);

    [[nodiscard]] bool isNodeFrozen (NodeId id) const;

    static constexpr int maxFreezeBars = 256;

    // Owned here since it edits the graph.
    [[nodiscard]] FreezeRenderer& getFreezeRenderer() noexcept { return freezeRenderer; }

    // Decodes `file` into the Sampler and persists path.
    // Not undoable. False if unknown or unreadable.
    // joinNodeAdd as in finishInstantiatePlugin.
    [[nodiscard]] bool loadSample (NodeId id, const juce::File& file, bool joinNodeAdd = false);

    // loadSample() without the tree write.
    [[nodiscard]] bool loadSampleLive (NodeId id, const juce::File& file);

    [[nodiscard]] const juce::String& getLastSampleError() const noexcept { return lastSampleError; }

    // --- Drum Kit, in ProjectControllerDrumKit.cpp ------------------------------
    // Each edit is one undo step; false if refused.

    // Loads onto `pad`, dropping its custom name.
    [[nodiscard]] bool loadDrumPadSample (NodeId id, int pad, const juce::File& file);

    // Fills `pad` onward into empty pads, no wrap.
    // Extras count as `skipped`. False if nothing loaded.
    using DrumPadLoadResult = loom::DrumPadLoadResult;
    [[nodiscard]] DrumPadLoadResult loadDrumPadSamples (NodeId id, int pad, const juce::Array<juce::File>& files);

    // Keeps params; also removes its output port.
    [[nodiscard]] bool clearDrumPad (NodeId id, int pad);

    // Renames pad, params and port together.
    // Empty restores the file name.
    [[nodiscard]] bool renameDrumPad (NodeId id, int pad, juce::String name);

    // Swaps in the cached reversed or forward buffer.
    [[nodiscard]] bool setDrumPadReverse (NodeId id, int pad, bool reversed);

    // Pad port 100 + pad, or main mix.
    [[nodiscard]] bool setDrumPadOutput (NodeId id, int pad, bool toPort);

    // Audition only, no undo step.
    [[nodiscard]] bool auditionDrumPad (NodeId id, int pad, float velocity, bool noteOn);

    // --- Drum Synth -----------------------------------------------------------

    // One undo step: Type, Root, Voices, Key Track and exposure.
    // The old Type's modulation ports and wires are dropped.
    [[nodiscard]] bool setDrumSynthType (NodeId id, int type);

    // Plays one hit at `note`, ignoring Listen. No undo step.
    [[nodiscard]] bool auditionDrumSynth (NodeId id, int note, float velocity);

    // --- Chord ----------------------------------------------------------------

    // Arms Learn: -1 the main shape, 0..7 a slot.
    // The same target again disarms. Returns the armed one.
    [[nodiscard]] int armChordLearn (NodeId id, int target);

    // The current Type's hit at Root, after Level.
    // Message thread; empty for an unknown node.
    [[nodiscard]] std::vector<float> renderDrumSynthPreview (NodeId id, double sampleRate) const;

    // --- Drum Pattern ---------------------------------------------------------

    // Refused whole if any hit is invalid:
    // out of range or off-grid,
    // past the end or duplicated.
    // Lengths become one step. One undo step.
    [[nodiscard]] bool setDrumPatternSteps (NodeId id, std::vector<MidiNoteDescriptor> notes, double patternLengthBeats);

    // setSequencerRate's twin. False if nothing changes.
    bool setDrumPatternRate (NodeId id, int newDivisionIndex);

    // Picks node `id`'s MIDI input device; "" is None.
    // Opens it, then mirrors id/name, one undo step.
    // ok=false, unchanged, if invalid or unopenable.
    // Independent of Settings > MIDI.
    using PianoInputDeviceResult = loom::PianoInputDeviceResult;
    [[nodiscard]] PianoInputDeviceResult setPianoInputDevice (NodeId id, const juce::String& identifier);

    // Hot-plug: reapplies each persisted device id.
    // Covers unplug and replug. Not a user edit.
    void refreshPianoInputDevices();

    // Like setPianoInputDevice, but opens in background.
    // `done` fires once on the message thread.
    // `superseded`: a newer call owns the outcome.
    using MidiOutputDeviceResult = loom::MidiOutputDeviceResult;
    void setMidiOutputDevice (NodeId id, const juce::String& identifier,
                              std::function<void (MidiOutputDeviceResult)> done);

    // MidiOutput hot-plug counterpart.
    void refreshMidiOutputDevices();

    // Windowed waveform peaks, zoom-aware.
    // endSeconds <= 0 means end of file.
    // buckets clamps to [16, 4096]; window is echoed back.
    // ok is false for unreadable files.
    // Must never INSERT into audioLoopSampleCache: the audio
    // thread reads it. Not const, due to AudioFormatManager.
    using SampleWaveformWindow = loom::SampleWaveformWindow;
    [[nodiscard]] SampleWaveformWindow getSampleWaveformWindow (const juce::String& path, double startSeconds,
                                                                 double endSeconds, int buckets);

    // Test-only: is `path` decoded in audioLoopSampleCache?
    [[nodiscard]] bool isAudioLoopPathCached (const juce::String& path) const;

    // Test-only: same for sampleDecodeCache.
    [[nodiscard]] bool isSamplePathDecodeCached (const juce::String& path) const;
    [[nodiscard]] int getSampleDecodeCount() const noexcept { return sampleDecodeCount; }

    // For LoomAudioEngine to bind to.
    [[nodiscard]] TransportState& getTransportState() noexcept { return graphModel.getTransportState(); }

    // For LoomAudioEngine's deliverBlock() calls.
    [[nodiscard]] ModulationRouter& getModulationRouter() noexcept { return graphModel.getModulationRouter(); }

    // Silent no-ops without a live editor. Don't infer
    // button state from these; see setPluginGuiStateCallback().
    bool showPluginGui (NodeId id);
    void hidePluginGui (NodeId id);

    // Retries loading a plugin node left metadata-only, e.g. by a
    // scan timeout at project load. Blocks for the isolated scan.
    bool reloadMetadataOnlyPlugin (NodeId id, double sampleRate, int blockSize);

    // Fires on every editor visibility change, §5.2.
    void setPluginGuiStateCallback (std::function<void (NodeId, bool)> cb);

    using ParamChange = loom::ParamChange;

    // Finds plugin params changed by their own GUI.
    // Mirrors them like setParam() and returns them.
    // Scans exposed params only, so it's cheap.
    // Test wrapper around pollAllNodeState().
    [[nodiscard]] std::vector<ParamChange> syncPluginParams();

    // Reports sandboxed nodes whose crashed state changed.
    // It flips on a background thread, so poll it.
    using CrashStateChange = loom::CrashStateChange;
    [[nodiscard]] std::vector<CrashStateChange> syncPluginCrashState();

    // Level meters, "meter-update". No diffing needed.
    // Every edge reports, with defaults where not applicable.
    // `wanted` skips edges before any polling. Empty means all.
    // readsPeaks: an audio edge a peak meter node displays.
    using EdgeMeterLevel = loom::EdgeMeterLevel;
    [[nodiscard]] std::vector<EdgeMeterLevel> pollEdgeMeters (const std::function<bool (EdgeId)>& wanted = {}) const;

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
    using ChordChange = loom::ChordChange;

    using GranularChange = loom::GranularChange;

    using PitchTrackerChange = loom::PitchTrackerChange;

    using MeterNodeChange = loom::MeterNodeChange;

    using SaturationStateChange = loom::SaturationStateChange;

    using SaturationCurveChange = loom::SaturationCurveChange;

    using RecorderState = loom::RecorderState;

    using HardwareInputState = loom::HardwareInputState;

    using MixerRecordState = loom::MixerRecordState;

    // Pulled, not pushed. `sinceCount` fetches new buckets only.
    // ok is false for unknown or wrong-kind nodes.
    using RecorderWaveformDelta = loom::RecorderWaveformDelta;
    [[nodiscard]] RecorderWaveformDelta getRecorderWaveform (NodeId id, int sinceCount) const;

    // Pulled on demand. In-memory only, carries no paths.
    using RecorderTake = loom::RecorderTake;
    [[nodiscard]] std::vector<RecorderTake> getRecorderTakeHistory (NodeId id) const;

    [[nodiscard]] const juce::String& getLastRecorderExportError() const noexcept { return lastRecorderExportError; }

    // Copies take `takeIndex`, 0 = oldest, verbatim.
    // Paths come from node history, never the frontend.
    // False sets getLastRecorderExportError().
    bool exportRecorderTake (NodeId id, int takeIndex, const juce::File& destination);

    using MidiRecorderState = loom::MidiRecorderState;

    // Pulled on demand, without notes. In-memory only.
    using MidiRecorderTake = loom::MidiRecorderTake;
    [[nodiscard]] std::vector<MidiRecorderTake> getMidiRecorderTakeHistory (NodeId id) const;

    // New PianoRoll from take `takeIndex`, one undo step.
    // invalidNodeId for bad node or index.
    [[nodiscard]] NodeId createPianoRollFromMidiRecorderTake (NodeId id, int takeIndex);

    [[nodiscard]] const juce::String& getLastMidiRecorderExportError() const noexcept { return lastMidiRecorderExportError; }

    // Writes a take as MIDI. False sets
    // getLastMidiRecorderExportError().
    bool exportMidiRecorderTake (NodeId id, int takeIndex, const juce::File& destination);

    // Pulled, not pushed, like getRecorderWaveform().
    using ResamplerWaveformDelta = loom::ResamplerWaveformDelta;
    [[nodiscard]] ResamplerWaveformDelta getResamplerWaveform (NodeId id, int sinceCount) const;

    // Decodes, publishes and persists section `index`.
    // False for bad node, index or file.
    [[nodiscard]] bool setResamplerSection (NodeId id, int index);

    // Stored section's peaks, by `(nodeId, index)`.
    // Paths never cross the bridge. See ok on failure.
    [[nodiscard]] SampleWaveformWindow getResamplerSectionWaveform (NodeId id, int index, int buckets);

    // Longest upstream latency at Audio In, in ms.
    // Positive moves the start point later.
    // Clamped to +/-500ms. 0 for bad nodes.
    [[nodiscard]] double getResamplerAutoStartOffsetMs (NodeId id) const;

    // Removes the entry; the WAV stays for undo.
    // Selection moves to the nearest remaining section.
    // False for bad node or index.
    [[nodiscard]] bool deleteResamplerSection (NodeId id, int index);

    // Descriptor and persist only.
    [[nodiscard]] bool renameResamplerSection (NodeId id, int index, juce::String name);

    // Fires or releases the voice, bypassing undo.
    void triggerResamplerPlayback (NodeId id, bool on);

    [[nodiscard]] const juce::String& getLastResamplerExportError() const noexcept { return lastResamplerExportError; }

    // Copies the SELECTED section's WAV verbatim.
    // False sets getLastResamplerExportError().
    bool exportResamplerSection (NodeId id, int index, const juce::File& destination);

    // "Convert to Sampler" or "Copy to Sampler".
    // New Sampler with the section, start and gain.
    // Replace rewires and deletes; Audio In edges drop.
    // One undo step. invalidNodeId on failure.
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

    // One node pass per ~30Hz tick for all polls.
    [[nodiscard]] AllNodeStateSnapshot pollAllNodeState();

    // Every modulated param's live value, no side effects.
    [[nodiscard]] std::vector<ModulatedValueChange> pollModulatedValues() const;

    // Once per drag gesture, not per frame, §2.3.
    void moveNode (NodeId id, juce::Point<float> position);

    // One drag gesture, all nodes, one undo step.
    void moveNodes (const std::vector<NodeMove>& moves);

    // Toggles Overview membership, one undo step.
    // Unknown ids are ignored.
    void setNodeInOverview (NodeId id, bool inOverview);

    // Plugin "Audio thread only" toggle. One undo step.
    void setNodeAudioThreadOnly (NodeId id, bool audioThreadOnly);

    // --- Arrangement panel --------------------------------------------------

    // The live, normalized arrangement. Message thread only.
    [[nodiscard]] const ArrangementState& getArrangement() const noexcept { return arrangement; }

    // Normalizes, persists and publishes, one undo step.
    // False if a lane exceeds maxFlatSegments.
    // No-op edits open no undo step.
    bool setArrangement (ArrangementState next);

    using AudioLoopTracksEdit = loom::AudioLoopTracksEdit;

    // Arrangement plus Audio Loops as ONE undo step.
    // Refused whole on any failure.
    bool setArrangementAndAudioLoops (ArrangementState next, const std::vector<AudioLoopTracksEdit>& edits);

    // Adds or removes a lane, one undo step.
    // New switch lanes get a whole-song Auto clip.
    // AudioLoop/PianoRoll lanes start empty.
    // May set a default song end. False if unsupported.
    bool setNodeInArrangement (NodeId id, bool inArrangement);

    // Seek applied at the next sub-block. No undo.
    void seekTransport (double ppq);

    // The lane's Resume button. No undo.
    void resumeArrangementLane (NodeId id);

    // Lanes a live manual pick detached until the next Stop. Never saved.
    [[nodiscard]] const std::set<NodeId>& getDetachedArrangementLanes() const noexcept { return detachedArrangementLanes; }

    // Live plays as if there were no arrangement.
    // Leaving reattaches lanes. Going Live disarms Record.
    // Saved with the project, no undo.
    void setArrangementLive (bool live);
    [[nodiscard]] bool isArrangementLive() const;
    // What playback follows: Live, unless a song export overrides it.
    [[nodiscard]] bool arrangementPlaysLive() const;

    // Adds or removes a knob's automation lane.
    // Group mirrors resolve to the real param.
    // New lanes are flat at the current value.
    // False for invalid params or lane limits.
    bool setParamInArrangement (NodeId id, uint32_t paramId, bool inArrangement);

    // Reattaches one detached automation lane, for Resume.
    void resumeAutomationLane (NodeId id, uint32_t paramId);

    // Lanes detached by live knobs until Stop.
    [[nodiscard]] const std::set<std::pair<NodeId, uint32_t>>& getDetachedAutomationLanes() const noexcept
    {
        return detachedAutomationLanes;
    }

    // Current clip id per lane, keyed "nodeId" or
    // "nodeId:paramId". Gaps omitted; empty when stopped.
    [[nodiscard]] std::map<juce::String, uint32_t> getCurrentArrangementSegments() const;

    // --- Automation record --------------------------------------------------
    //
    // Session state, never saved; load turns it off.
    // Disarming mid-run commits takes, i.e. punch out.
    // Arming while Live leaves Live.
    void setArrangementRecord (bool armed);
    [[nodiscard]] bool isArrangementRecordArmed() const noexcept { return recordArmed; }
    [[nodiscard]] bool isRecordRunActive() const;

    // 30Hz: closes takes at wraps and auto-stops.
    void pollArrangementRecording();

    using RecordingTakeView = loom::RecordingTakeView;
    [[nodiscard]] std::vector<RecordingTakeView> collectRecordingTakes();

    // Bumped per commit, so the UI refetches arrangement.
    [[nodiscard]] uint32_t getRecordingCommitCount() const noexcept { return recordCommitCount; }

    // New toast messages, like lane or clip limits.
    [[nodiscard]] juce::StringArray consumeRecordingNotices();

    // True while `(nodeId, paramId)` has an open take.
    [[nodiscard]] bool isParamRecording (NodeId nodeId, uint32_t paramId) const
    {
        return openAutomationTakes.count ({ nodeId, paramId }) != 0;
    }

    // Overview position, independent of canvasPosition.
    // Once per gesture. Unknown ids ignored.
    void setOverviewNodePosition (NodeId id, juce::Point<float> position);

    // One undo step per gesture.
    void setOverviewNodePositions (const std::vector<NodeMove>& moves);

    // Full clone offset by `offset`, one undo step.
    // Plugin state is captured live; samples re-decode.
    // Groups deep-copy. invalidNodeId if unknown.
    // sampleRate/blockSize only matter for plugins.
    [[nodiscard]] NodeId duplicateNode (NodeId id, juce::Point<float> offset,
                                        double sampleRate, int blockSize);

    // Batch duplicate, one undo step.
    // Edges with both ends inside are recreated.
    // Unknown ids are skipped, so results can be shorter.
    // `targetParent` moves copies there; invalidNodeId is root.
    // Empty if it is no Group, or copied.
    [[nodiscard]] std::vector<NodeId> duplicateNodes (const std::vector<NodeId>& ids, juce::Point<float> offset,
                                                       double sampleRate, int blockSize,
                                                       std::optional<NodeId> targetParent = std::nullopt);

    // --- Node presets ---
    using PresetSaveResult = loom::PresetSaveResult;

    // Saves `id`'s descriptor and live plugin state.
    // Never captures Control edges or MIDI mappings.
    //
    // Rejects Group and group I/O nodes.
    // I/O failures are reported via `error`.
    // `presetsRoot` is overridable for tests.
    //
    // `forcedName` overwrites a same-named preset.
    // "Make Default Preset" uses it, ignoring custom labels.
    [[nodiscard]] PresetSaveResult saveNodeAsPreset (NodeId id, juce::File presetsRoot = presetsRootFolder(),
                                                     juce::String forcedName = {});

    // New node from `presetFile`, one undo step.
    // Plugins reinstantiate and restore state.
    // Samplers reload their sample.
    // invalidNodeId if corrupt or the plugin fails.
    [[nodiscard]] NodeId createNodeFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                               NodeId parentGroupId, double sampleRate, int blockSize);

    // Rewrites `name` only, so the path stays stable.
    // Blank or unreadable returns false.
    [[nodiscard]] bool renamePresetFile (const juce::File& presetFile, const juce::String& newName);

    // False if missing or undeletable.
    [[nodiscard]] bool deletePresetFile (const juce::File& presetFile);

    // --- Group presets ---
    // Snapshots a Group's whole subtree, edges and mirrors.
    // Ids and positions are kept verbatim for references.
    // Excludes MIDI mappings and boundary-crossing edges.
    // Non-Groups are rejected. Uses root "LoomGroupPreset".
    [[nodiscard]] PresetSaveResult saveGroupAsPreset (NodeId groupId, juce::File presetsRoot = presetsRootFolder());

    // Restores a group preset as one undo step.
    // Ids are remapped; positions offset to `position`.
    // invalidNodeId if corrupt. Failed plugin members are
    // dropped with their edges.
    [[nodiscard]] NodeId createGroupFromPreset (const juce::File& presetFile, juce::Point<float> position,
                                                NodeId parentGroupId, double sampleRate, int blockSize);

    // Copies nodes from another .loomproj on disk.
    // One undo step, keeping relative layout.
    // Groups bring subtrees; edges need both ends.
    // Skips group I/O ids and failed plugins.
    // Returns new top-level ids; empty if unreadable.
    [[nodiscard]] std::vector<NodeId> importNodesFromProject (const juce::File& projectFile,
                                                              const std::vector<NodeId>& sourceIds,
                                                              juce::Point<float> position, NodeId parentGroupId,
                                                              double sampleRate, int blockSize);

    // --- Node grouping ---
    // Collapses `memberIds` into a Group with I/O nodes.
    //
    // Crossing Audio/Midi edges get new group ports.
    // Else they'd be live but invisible.
    // Control edges are left as-is, a known gap.
    //
    // One undo step. invalidNodeId if empty or unknown.
    [[nodiscard]] NodeId createGroup (std::vector<NodeId> memberIds, juce::String name);

    // Palette "Group": an empty Group with I/O nodes.
    // Separate so createGroup() keeps its guard.
    [[nodiscard]] NodeId createEmptyGroup (juce::Point<float> canvasPosition, NodeId parentGroupId,
                                           juce::String name = "Group");

    // Dissolves a Group, promoting members one level.
    // One undo step. False for non-Groups.
    [[nodiscard]] bool ungroupNode (NodeId groupId);

    // False for unknown or non-Group nodes.
    [[nodiscard]] bool renameGroup (NodeId groupId, juce::String name);

    // --- Math node ---
    // Add/remove the highest input; 2..8 bounds.
    [[nodiscard]] bool addMathInput (NodeId nodeId);
    [[nodiscard]] bool removeMathInput (NodeId nodeId);

    // --- MIDI Splitter node ---
    // Add or remove outputs; 2..8 bounds.
    [[nodiscard]] bool addMidiSplitterOutput (NodeId nodeId);
    [[nodiscard]] bool removeMidiSplitterOutput (NodeId nodeId, PortId portId);

    // --- Macro node ---
    // Adds one knob. False at `maxKnobs`.
    [[nodiscard]] bool addMacroKnob (NodeId nodeId);

    // Removes 1-based knob and its edges.
    // False for bad index or the last knob.
    // Higher knobs RENUMBER; re-read the descriptor.
    [[nodiscard]] bool removeMacroKnob (NodeId nodeId, int knobIndex);

    // Renames knob and port together.
    [[nodiscard]] bool renameMacroKnob (NodeId nodeId, int knobIndex, juce::String name);

    // Renames a Macro node.
    [[nodiscard]] bool renameMacroNode (NodeId nodeId, juce::String name);

    // --- Button Macro node ---
    // Adds a Control Out plus Midi Out pair.
    // False at `maxButtons` or for wrong nodes.
    [[nodiscard]] bool addButtonMacroButton (NodeId nodeId);

    // Removes a button and its edges.
    // False if unknown or the last button.
    // Surviving ids are never renumbered.
    [[nodiscard]] bool removeButtonMacroButton (NodeId nodeId, uint32_t buttonId);

    // Renames the button and its Control Out port.
    [[nodiscard]] bool renameButtonMacroButton (NodeId nodeId, uint32_t buttonId, juce::String name);

    // Writes straight to the processor, no undo.
    // Unknown ids are ignored.
    void pressButtonMacroButton (NodeId nodeId, uint32_t buttonId, bool down);

    // Adds a port to a group I/O node.
    // Mirrored on the Group with flipped direction.
    // Both share the PortId. Returns 0 on failure.
    [[nodiscard]] PortId addGroupPort (NodeId ioNodeId, PortKind kind, juce::String name);

    // Removes the port, its mirror and their edges.
    [[nodiscard]] bool removeGroupPort (NodeId ioNodeId, PortId portId);

    // Renames both the port and its mirror.
    [[nodiscard]] bool renameGroupPort (NodeId ioNodeId, PortId portId, juce::String name);

    // Undo/redo, then resync GraphModel from the tree.
    //
    // Plugins with unchanged shape keep their live instance.
    // Others are reloaded, hence sampleRate/blockSize.
    // Live state is captured BEFORE the resync.
    // So untouched plugins keep their parameters.
    void undo (double sampleRate, int blockSize);
    void redo (double sampleRate, int blockSize);

    using UndoOutcome = loom::UndoOutcome;
    [[nodiscard]] const UndoOutcome& getLastUndoOutcome() const noexcept { return lastUndoOutcome; }

    [[nodiscard]] bool canUndo() const;
    [[nodiscard]] bool canRedo() const;

    // See ProjectState::beginStepGroup.
    void beginUndoGroup() { projectState.beginStepGroup(); }
    void endUndoGroup() { projectState.endStepGroup(); }

    // --- Persistence, §7, M8 ---
    // Captures plugin state into the tree, writes XML.
    // Not via saveFrom(), which wipes undo history.
    // False if the file couldn't be written.
    [[nodiscard]] bool saveProjectToFile (const juce::File& file);

    // Autosave path, avoiding message-thread freezes.
    //
    // Captures only touched plugins or open editors.
    // Skipping others is exact.
    //
    // The write runs on a background thread.
    // currentProjectFile/dirty update synchronously.
    void autosaveToFile (const juce::File& file);

    // Loads `file`, resyncing and reloading plugins.
    // False, untouched, if missing or invalid.
    [[nodiscard]] bool loadProjectFromFile (const juce::File& file, double sampleRate, int blockSize);

    // Loads XML in memory, for File > Examples.
    // Untitled: Save asks, autosave stays off.
    [[nodiscard]] bool loadUntitledProjectFromXml (const juce::String& xml, double sampleRate, int blockSize);

    // File > New Project: discards without saving.
    // Rebuilds the constructor's blank state, with defaultTempo.
    // Plugin editors close first. Discarded history is gone.
    void newProject (double defaultTempo);

    // Last saved or loaded file, else an empty File.
    // The autosave timer reads this too.
    [[nodiscard]] juce::File getCurrentProjectFile() const noexcept { return currentProjectFile; }

    // True if the tree changed since the last save/load.
    // Previews never dirty it.
    // Also true after a failed autosave write, to retry.
    [[nodiscard]] bool isDirty() const noexcept
    {
        return dirty || autosaveWriteFailed.load() || pluginStateWatcher.hasPending();
    }

    [[nodiscard]] const GraphModel& getGraphModel() const noexcept { return graphModel; }

    // Mutable graph, only for the audio engine.
    // Topology edits still go through GraphModel's mutators.
    [[nodiscard]] LoomProcessorGraph& getAudioProcessorGraph() noexcept
    {
        return graphModel.getAudioProcessorGraph();
    }
    [[nodiscard]] const LoomProcessorGraph& getAudioProcessorGraph() const noexcept
    {
        return graphModel.getAudioProcessorGraph();
    }

    // Debugging: the canvas should match this.
    [[nodiscard]] juce::String dumpProjectXml() const;

    // "Recorded Takes" beside the project, else per-user.
    // All recording paths write here.
    //
    // DESIGN NOTE: Recorders share one folder and numbering.
    // Per-node folders would need processors to know ids.
    [[nodiscard]] juce::File recordingsFolderForCurrentProject() const;

private:
    // Declared before graphModel, so plugins never outlive it.
    PluginStateWatcher pluginStateWatcher;
    // Moves reports into dirty and the autosave set.
    void collectPluginStateChanges();

    GraphModel graphModel;
    ProjectState projectState;

    // Declared after graphModel, so destroyed first.
    FreezeRenderer freezeRenderer { graphModel };
    NodeId nextNodeId = 1;

    // Every node inside `groupId`, recursively. By value,
    // since callers mutate getAllNodes()'s map.
    [[nodiscard]] std::vector<NodeId> collectGroupDescendants (NodeId groupId) const;

    // openUndoStep false folds into the caller's step.
    void removeNodeImpl (NodeId id, bool openUndoStep);

    // Autosave/isDirty support. See `DirtyTracker`.
    DirtyTracker dirtyTracker;
    bool& dirty = dirtyTracker.dirty;

    // See `TouchedNodeTracker` in ProjectTreeListeners.h.

    // Shared body of undo() and redo().
    void undoOrRedo (bool isUndo, double sampleRate, int blockSize);
    UndoOutcome lastUndoOutcome;

    // Fast path for changes inside existing nodes.
    // Applies them in place; processors survive.
    // Returns false before mutating anything otherwise.
    [[nodiscard]] bool tryApplyNodeUndoDelta (const TouchedNodeTracker& touched);

    // One touched node's in-place undo plan.
    // `structural` allows Group moves and freezes.
    // Partial rebuild only.
    struct NodeUndoPlan
    {
        NodeDescriptor target;
        std::vector<std::pair<uint32_t, float>> paramValues;
        std::vector<std::pair<uint32_t, bool>> paramExposed;
        std::vector<std::pair<uint32_t, float>> armWriteBack;
        std::vector<int> reversedPads;
        bool reshape = false, audioThreadOnly = false, pattern = false, curve = false, waveform = false,
             sample = false, audioLoop = false, parentGroup = false, freeze = false;
    };
    [[nodiscard]] std::optional<NodeUndoPlan> planNodeUndo (NodeId id, bool structural);
    void applyNodeUndoPlan (const NodeUndoPlan& plan);

    // Rebuilds only the changed nodes, keeping others.
    // False if an edge couldn't be restored.
    // The caller then does a full rebuild.
    [[nodiscard]] bool tryApplyPartialRebuild (double sampleRate, int blockSize, const TouchedNodeTracker& touched);

    // Opens no undo step of its own.
    void applyNodeMoves (const std::vector<NodeMove>& moves);

    // --- Arrangement panel internals ---
    ArrangementState arrangement;
    std::set<NodeId> detachedArrangementLanes;
    std::set<std::pair<NodeId, uint32_t>> detachedAutomationLanes;

    // Beat the last Stop left, -1 if forgotten.
    double resumeBeats = -1.0;

    // Switches, their inputs and automatable params.
    [[nodiscard]] ArrangementTargets collectArrangementTargets() const;

    // Resolves Group mirrors to the real param.
    [[nodiscard]] std::pair<NodeId, uint32_t> resolveMirroredParam (NodeId id, uint32_t paramId) const;

    // Drops detach entries whose lane no longer exists.
    void pruneDetachedArrangementLanes();

    // Publishes automation lanes as route specs.
    void publishAutomationLanes();

    // A knob move while playing detaches its lane.
    // Called via onManualParamEdit outside record runs.
    void detachAutomationLaneForManualEdit (NodeId id, uint32_t paramId);

    // Normalizes and republishes from ProjectState.
    // Never writes ProjectState.
    void rebuildArrangementFromProjectState();

    // Renormalize after graph edits, without new transactions.
    // So it joins the edit's undo step.
    void pruneArrangementAfterGraphEdit();

    // Pushes song region and lanes to the audio side.
    void republishArrangement();

    // Fresh lane snapshot for every switch.
    void publishArrangementLanes();

    // Sets arrangement mode on AudioLoops and PianoRolls.
    void publishNodeArrangementModes();

    // Manual picks while playing detach the lane.
    void detachArrangementLaneForManualPick (NodeId id);

    // --- Automation record internals. Message thread only, never saved. ---
    struct AutomationTake
    {
        uint32_t takeId = 0;
        NodeId nodeId = invalidNodeId;
        uint32_t paramId = 0;
        double startBeats = 0.0;
        std::vector<AutomationTakePoint> points;   // song beats, knob-taper fraction.
        float valueBeforeTake = 0.5f;              // fraction, for a new lane's flat clip.
        size_t pushedPoints = 0;                   // how many points the UI saw.
    };

    struct SwitchTake
    {
        uint32_t takeId = 0;
        NodeId nodeId = invalidNodeId;
        double startBeats = 0.0;
        std::vector<SwitchTakeChange> changes;     // song beats, active input, 0 = nothing.
        size_t pushedChanges = 0;
    };

    bool recordArmed = false;
    // Song export renders arrangement despite Live mode.
    bool songExportOverridesLive = false;
    std::map<std::pair<NodeId, uint32_t>, AutomationTake> openAutomationTakes;
    std::map<NodeId, SwitchTake> openSwitchTakes;
    uint32_t recordJumpCount = 0;      // TransportState::getJumpCount() last seen.
    uint32_t nextRecordTakeId = 1;
    uint32_t recordCommitCount = 0;
    bool recordLimitNoticed = false;   // one lane-limit toast per run.
    juce::StringArray recordNotices;

    // Set during programmatic edits, so no take latches.
    bool recordHookSuspended = false;

    // Continuous MIDI Learn mappings, for effective values.
    struct MidiDepthRoute
    {
        uint32_t mappingId = 0;
        NodeId nodeId = invalidNodeId;
        uint32_t paramId = 0;
        float amount = 0.0f;
        bool unipolar = false;
    };
    std::vector<MidiDepthRoute> midiDepthRoutes;

    // Real, continuous, non-mirror param of a non-Group.
    [[nodiscard]] bool isAutomatableParam (NodeId nodeId, uint32_t paramId) const;

    // Heard value without a lane, as knob fraction.
    // Knob plus MIDI mappings; Control edges excluded.
    [[nodiscard]] float effectiveParamFraction (NodeId nodeId, uint32_t paramId);

    // valueBeforeTake, only if a run could latch now.
    [[nodiscard]] std::optional<float> recordableFractionBefore (NodeId id, uint32_t paramId);

    // Every hand move of a knob lands here.
    // Detaches the lane, or records during a run.
    void onManualParamEdit (NodeId id, uint32_t paramId, std::optional<float> fractionBefore);

    // Beat position, handling audio-thread jumps first.
    [[nodiscard]] double recordPositionBeats();

    // Closes takes after an audio-thread jump.
    void syncRecordingJumps();

    // Drains landing queues into open switch takes.
    void drainSwitchTakeQueues();

    // Closes all takes at `atBeats`, one undo step.
    void closeRecordingTakes (double atBeats);

    // Drops all open takes unwritten.
    void dropRecordingTakes();

    // Drops open takes whose node no longer exists.
    void pruneRecordingTakes();

    // Turns a Clips node's landing reports on or off.
    void setSwitchChangeReporting (NodeId id, bool on);

    // Nodes touched since the last save or load.
    // autosaveToFile() uses it to pick plugin captures.
    TouchedNodeTracker saveTouchedTracker;

    // Set by a failed background write, so it retries.
    std::atomic<bool> autosaveWriteFailed { false };

    // One thread keeps autosave writes ordered.
    // Jobs capturing `this` are safe: destruction waits.
    // Never callAsync from them. Declare after members used.
    juce::ThreadPool autosaveWritePool { 1 };

    juce::File currentProjectFile;

    PluginHost pluginHost;
    PluginGuiManager pluginGuiManager;
    PluginScanner pluginScanner;

    // Shared by loadSample() and reloadLiveSamplerNodes().
    juce::AudioFormatManager sampleFormatManager;
    juce::String lastSampleError;
    juce::String lastRecorderExportError;   // see exportRecorderTake().
    juce::String lastMidiRecorderExportError;   // see exportMidiRecorderTake().
    juce::String lastResamplerExportError;   // see exportResamplerSection().

    // Decoded Sampler/Granular files, keyed by path.
    // Changed mtime or size re-decodes. LRU eviction;
    // the newest entry always stays.
    // audioLoopSampleCache differs: never evicted.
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
    int sampleDecodeCount = 0;   // real decodes only, for tests.

    // Cached decode. nullopt if missing or unreadable.
    [[nodiscard]] std::optional<DecodedSample> decodeSampleCached (const juce::File& file);

    // AudioLoop decodes, keyed by path.
    // Ref-counted, so raw pointers in ResolvedClip stay valid.
    // Changed files re-decode.
    struct AudioLoopCachedSample
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 44100.0;
        juce::Time modified;
        juce::int64 fileSize = 0;
    };
    std::unordered_map<juce::String, AudioLoopCachedSample> audioLoopSampleCache;

    // Replaced decodes. Published clips may still borrow them.
    std::vector<std::shared_ptr<const juce::AudioBuffer<float>>> replacedAudioLoopBuffers;

    // Reversed copies, built lazily from forward decodes.
    // AudioLoopProcessor never learns about "reversed".
    // Never evicted either.
    std::unordered_map<juce::String, AudioLoopCachedSample> audioLoopReversedSampleCache;

    // Cached or new decode; nullopt on failure.
    // Callers log. `reversed` picks the reversed cache.
    [[nodiscard]] std::optional<AudioLoopCachedSample> resolveAudioLoopSample (const juce::File& file, bool reversed);

    // Resolves every clip in `tracks`.
    [[nodiscard]] std::vector<AudioLoopProcessor::ResolvedTrack>
        resolveAudioLoopTracks (const std::vector<AudioLoopTrackDescriptor>& tracks);

    // For syncPluginCrashState()'s diff. Stale ids harmless.
    std::unordered_map<NodeId, bool> lastKnownCrashedState;

    // Like addGroupPort(), optionally joining the caller's
    // undo transaction, for createGroup().
    PortId addGroupPortToTree (NodeId ioNodeId, PortKind kind, juce::String name, bool openTransaction);

    // Applies `(channel, kind)` to tunnels, one undo step.
    // Pre-validated; a cycle refusal skips that tunnel.
    void applyTunnelChanges (const std::vector<NodeId>& ids, const juce::String& channel, PortKind kind);

    // Every tunnel on `channel`; empty for an empty channel.
    [[nodiscard]] std::vector<NodeId> tunnelsOnChannel (const juce::String& channel) const;

    // Clone body without a transaction; recurses Groups.
    // Records ids in `idMap`, descriptors in `finalDescriptors`.
    // Persist THOSE: GraphModel lacks captured plugin state.
    // Else undo/redo reverts plugins to default.
    // invalidNodeId for unknown `id`.
    NodeId duplicateNodeNoTransaction (NodeId id, juce::Point<float> offset, double sampleRate, int blockSize,
                                       bool keepGroupExposure, std::unordered_map<NodeId, NodeId>& idMap,
                                       std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors);

    // Creates nodes from captured trees, one undo step.
    // `topOldIds` take parentGroupId; others remap.
    // Returns ids for ALL captured nodes, even failed plugins.
    // `sourceName` only labels logs.
    std::unordered_map<NodeId, NodeId> restoreCapturedNodes (const std::vector<juce::ValueTree>& nodeChildren,
                                                             const std::vector<juce::ValueTree>& edgeChildren,
                                                             const std::unordered_set<NodeId>& topOldIds,
                                                             juce::Point<float> delta, NodeId parentGroupId,
                                                             const juce::String& sourceName, double sampleRate,
                                                             int blockSize);

    // Restores audio, buses and devices. Live only.
    void rehydrateRestoredNode (const NodeDescriptor& desc, const juce::String& sourceName);

    void appendModulatedValues (NodeId id, const NodeDescriptor& descriptor, std::vector<ModulatedValueChange>& out) const;

    // Recreates edges internal to `idMap` between copies,
    // keeping depth. Returns them for persisting.
    std::vector<Edge> reconnectDuplicatedInternalEdges (const std::unordered_map<NodeId, NodeId>& idMap);

    // Persists copies and edges as one undo step.
    void mirrorDuplicatedNodesAndEdges (const std::unordered_map<NodeId, NodeDescriptor>& finalDescriptors,
                                        const std::vector<Edge>& newEdges);

    static NodeDescriptor buildDescriptor (NodeKind kind, NodeId id, juce::Point<float> position);
    static NodeDescriptor buildPluginDescriptor (NodeId id, juce::Point<float> position,
                                                 const juce::AudioPluginInstance& instance,
                                                 const juce::PluginDescription& description);

    // Appends audio ports and buses to `d`, advancing
    // nextPortId. Shared with setPluginBusEnabled().
    static void buildPluginAudioPorts (const juce::AudioProcessor& instance, NodeDescriptor& d, PortId& nextPortId);

    // Shared scan, instantiate and describe path for loaders.
    // Adds to the live graph only, not projectState.
    [[nodiscard]] PluginLoadResult loadPluginInto (NodeId id, juce::Point<float> position, const juce::String& path,
                                                   bool sandboxed, double sampleRate, int blockSize);

    // Second half of loadPluginInto(), from a prepared load.
    // Message thread only.
    [[nodiscard]] PluginLoadResult finishLoadPluginInto (NodeId id, juce::Point<float> position, const juce::String& path,
                                                         bool sandboxed, double sampleRate, int blockSize,
                                                         PreparedPluginLoad prepared);

    // Applies the plugin's "default" preset, if any.
    // Runs before replaceNode(), keeping one undo step.
    [[nodiscard]] bool applyDefaultPresetToLoadedPlugin (NodeId id, const juce::String& pluginIdentifier,
                                                         NodeDescriptor& presetOut);

    // Reattaches live plugins after undo, redo or load.
    // Failed plugins stay metadata-only, §8 M6.
    //
    // Untouched nodes get `capturedLiveStates` reapplied.
    // The tree's pluginState is only written at save.
    // So it's stale for never-saved nodes.
    // This stops undo resetting other plugins' params.
    void reloadLivePluginNodes (double sampleRate, int blockSize,
                               const std::unordered_map<NodeId, juce::MemoryBlock>& capturedLiveStates = {},
                               const std::unordered_set<NodeId>& touchedNodeIds = {});
    bool reloadPluginNode (const NodeDescriptor& desc, double sampleRate, int blockSize,
                           const juce::MemoryBlock& stateToApply);

    // Rereads each Sampler's file into its fresh processor.
    // Missing files are logged and left silent.
    // `only` limits reloads, for partial rebuilds.
    void reloadLiveSamplerNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Drum Kit version. Missing files leave pads silent.
    void reloadLiveDrumKitNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Pushes a kit's pads, or one, live only.
    // pushDrumPadLive: false if the file fails.
    void pushDrumKitLive (NodeId id);
    bool pushDrumPadLive (NodeId id, int pad);

    // Common tail of Drum Kit edits, one undo step.
    void commitDrumKitEdit (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads);

    // AudioLoop version. Grows track buses first:
    // fresh processors start with exactly one.
    void reloadLiveAudioLoopNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Reopens PianoInput devices after rebuilds.
    // Missing devices stay closed but desired.
    void reloadLivePianoInputNodes (const std::unordered_set<NodeId>* only = nullptr);

    // MidiOutput version of the above.
    void reloadLiveMidiOutputNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Opens a new node's device. No-op otherwise.
    void openLiveMidiDevice (NodeId id, const NodeDescriptor& desc);

    // Republishes each Resampler's selected section.
    // Missing files are logged and left silent.
    void reloadLiveResamplerNodes (const std::unordered_set<NodeId>* only = nullptr);

    // Resyncs suspension and freeze players after rebuilds.
    // Missing files stay frozen and silent.
    void reloadLiveFreezes (const std::unordered_set<NodeId>* only = nullptr);

    // Installs the decoded freezeFile as target's player.
    bool loadFreezePlayer (NodeId target);

    // Wires into frozen nodes, or from members, lock.
    // Nodes lock if they or their contents are frozen.
    [[nodiscard]] bool freezeLocksEdge (NodeId from, NodeId to) const;
    [[nodiscard]] bool freezeLocksNodeOrContents (NodeId id) const;
    [[nodiscard]] bool edgeLockedByFreeze (EdgeId id) const;

    // Also locks Group mirrors of frozen params.
    [[nodiscard]] bool freezeLocksParam (NodeId id, uint32_t paramId) const;

    // True, logged, if `id` is frozen.
    // Every kind-specific editor must call this first.
    [[nodiscard]] bool refuseFrozenEdit (NodeId id, const char* what) const;

    // An open capture session WAV; segments are ranges.
    // One file per session, sliced on demand later.
    // Flushed after each append, so always readable.
    struct ResamplerCaptureSession
    {
        juce::File file;
        std::unique_ptr<juce::AudioFormatWriter> writer;

        // Capture-clock sample of the file's sample 0.
        // Section startSeconds measure from it.
        juce::int64 fileStartAbs = 0;
        juce::int64 writtenUpToAbs = 0;

        double sampleRate = 44100.0;
        int segmentCount = 0;
    };

    std::unordered_map<NodeId, ResamplerCaptureSession> resamplerSessions;

    // Anchored at preRollAbs, so negative offsets have audio.
    void beginResamplerSession (NodeId id, ResamplerCaptureProcessor& capture,
                                const ResamplerCaptureProcessor::CaptureEvent& event);

    // Adds, persists and selects a section from a Segment.
    void finishResamplerSegment (NodeId id, const ResamplerCaptureProcessor::CaptureEvent& event);

    // Appends ring audio up to `toAbs`, then flushes.
    // Lapped ranges are reported and skipped.
    void appendResamplerSessionAudio (NodeId id, ResamplerCaptureProcessor& capture, juce::int64 toAbs);

    // Also on teardown: writers never outlive processors.
    void closeResamplerSession (NodeId id);

    // Writes a section slice to a new stereo WAV.
    // False with `errorOut` on failure.
    // Export drops pre-roll; Convert to Sampler keeps it.
    bool writeResamplerSectionSlice (const ResamplerSection& section, const juce::File& destination,
                                     bool includePreRoll, juce::String& errorOut);

    // Drains capture events: open, add section, close.
    // Called from stop() and pollAllNodeState().
    // True if anything drained; ids in `drainedNodeIds`.
    bool drainResamplerCaptures (std::vector<NodeId>* drainedNodeIds = nullptr);

    // Decodes section `index` and publishes it.
    // False, logged, keeping the last published audio.
    bool decodeAndPublishResamplerSection (NodeId id, int index);

    // Prepares armed Recorders. Called from play()
    // and when arming during playback.
    void prepareArmedRecorderTakes();

    // Finalizes takes on stop and disarm.
    // `onlyNode` stops disarm from cutting other takes.
    void finalizeRecorderTakes (std::optional<NodeId> onlyNode = std::nullopt);

    // Opens Mixer channel takes for armed inputs.
    // Called before play, so channels stay aligned.
    void prepareArmedMixerTakes();

    // Also before removeMixerInput() shifts indices.
    void finalizeMixerTakes (std::optional<NodeId> onlyNode = std::nullopt);

    // MidiRecorder version of prepareArmedRecorderTakes().
    void prepareArmedMidiRecorderTakes();

    // Finalizes and commits MidiRecorder takes.
    // True if any committed. Disarm passes `onlyNode`,
    // else other recording nodes get cut short.
    bool finalizeMidiRecorderTakes (std::vector<NodeId>* committedNodeIds = nullptr,
                                    std::optional<NodeId> onlyNode = std::nullopt);

    // Pickup/scale takeover state, per mapping id.
    // Pruned by syncMidiModulationRoutes.
    struct MidiTakeoverState
    {
        // Pickup: hardware has crossed the target value.
        bool pickedUp = false;
        bool hasLastRawFraction = false;
        float lastRawFraction = 0.0f;

        // Scale: anchor captured when the mode engaged.
        bool hasScaleAnchor = false;
        float scaleAnchorRawFraction = 0.0f;
        float scaleAnchorTargetFraction = 0.0f;

        // Last fraction written, to detect external changes.
        bool hasLastAppliedFraction = false;
        float lastAppliedFraction = 0.0f;
    };
    std::unordered_map<MidiMappingId, MidiTakeoverState> midiTakeoverState;

    // Takeover arithmetic. nullopt means ignore the message.
    [[nodiscard]] static std::optional<float> resolveMidiTakeoverFraction (
        MidiTakeoverMode mode, MidiTakeoverState& state, float currentLiveFraction, float incomingFraction);

    // Group mirror persistence follows chains of any depth.
    // persistSourceChain follows groupExposedFromNode only.
    // persistMirrorChain follows exposedToGroup only.
    // One direction each, so they never bounce back.
    // Unexposing removes outer mirrors too, outermost first.
    // ProjectState removals are returned for later replay.
    struct GroupUnexpose
    {
        NodeId groupId = invalidNodeId;
        ParamDescriptor mirror;               // as it was before removal.
        NodeId sourceNodeId = invalidNodeId;
        uint32_t sourceParamId = 0;
        std::vector<EdgeId> mirrorPortEdges;  // edges that fed the mirror's own Control In.
    };
    [[nodiscard]] std::vector<GroupUnexpose> unexposeGroupParamChain (NodeId id, uint32_t paramId);
    // True opens a new transaction; false joins the open one.
    void persistGroupUnexposes (const std::vector<GroupUnexpose>& removals, bool openTransaction);

    // Old param id to new; empty means removed.
    using ParamRenumbering = std::map<uint32_t, std::optional<uint32_t>>;
    // Takes keyed by old ids must commit first.
    void closeAutomationTakesOn (NodeId id);
    // Moves automation lanes and MIDI mappings along.
    // Joins the open undo step.
    void followRenumberedParams (NodeId id, const ParamRenumbering& moved,
                                 const std::vector<std::pair<NodeId, uint32_t>>& droppedMirrors);
    std::function<void()> midiMappingsRewritten;

    void persistGroupExposedSourceChain (NodeId id, uint32_t paramId);
    void persistGroupExposedMirrorChain (NodeId id, uint32_t paramId);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProjectController)
};

} // namespace loom
