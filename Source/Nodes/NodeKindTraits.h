#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <functional>
#include <memory>
#include <optional>

namespace loom
{

class GraphModel;
class ModulationRouter;
struct AllNodeStateSnapshot;

/*  Node-kind registry. Every NodeKind's per-kind behaviour lives in one
    NodeKindTraits entry, defined in a <Kind>Traits.cpp file next to that
    kind's processor (e.g. GainTraits.cpp beside GainProcessor.cpp). The
    central code paths (ProjectController::buildDescriptor, GraphModel::
    addLiveNode, ProjectController::pollAllNodeState, ProjectState's
    save/load, GraphStateSerialization's bridge shape) look the entry up
    and call its hooks instead of switching on the kind.

    Every hook is optional: nullptr means "nothing kind-specific to do."
    Flags default to the behaviour most kinds share.

    Adding a kind: write its <Kind>Traits.cpp, declare its accessor in
    NodeKindRegistry.cpp's list, add both to CMakeLists.txt. Nothing else
    switches on NodeKind for these concerns. */

// Everything a pollState hook needs. Built once per node per ~30Hz tick on
// the message thread by ProjectController::pollAllNodeState.
struct NodePollContext
{
    GraphModel& graph;
    NodeId id;
    const NodeDescriptor& descriptor;
    AllNodeStateSnapshot& snapshot;

    // Writes a param value a plugin's own editor moved back into Loom's
    // model (ProjectController::setParam, automation recording suspended).
    const std::function<void (NodeId, uint32_t, float)>& applyPluginParamChange;
};

struct NodeKindTraits
{
    NodeKind kind {};

    // Bridge kind string (ui/src/types.ts's NodeKind union). nullptr
    // serialises as "unknown" and can't be created by name.
    const char* wireName = nullptr;

    // Whether the bridge's generic addNode("<wireName>") may create this
    // kind. False for kinds with a dedicated creation route (Group).
    bool creatableByName = true;

    // --- Descriptor ---------------------------------------------------

    // Fills a fresh node's ports/params and any kind-specific descriptor
    // defaults. id/kind/canvasPosition are already set.
    void (*buildDescriptor) (NodeDescriptor&) = nullptr;

    // Kind-specific param flag derivation run after the generic name-based
    // log taper, on both a fresh build and every project load/undo.
    void (*deriveParamFlags) (NodeDescriptor&) = nullptr;

    // --- Live processor -------------------------------------------------

    // The kind's single live processor. nullptr for kinds with no live
    // processor (Group, Note) and for the multi-node kinds GraphModel wires
    // itself (FeedbackDelay, Resampler, MidiSwitch, ButtonMacro) or
    // PluginHost loads (PluginInstance). Runs before the node joins the
    // graph, so it may push state the graph reads while preparing it
    // (Limiter's lookahead latency).
    std::unique_ptr<juce::AudioProcessor> (*createProcessor) (const NodeDescriptor&) = nullptr;

    // Hands non-param state to a freshly added processor: patterns, drawn
    // curves, ModulationRouter output cells, switch schedules. Runs after
    // GraphModel's generic ParameterizedNode param restore.
    void (*restoreLiveState) (juce::AudioProcessor&, const NodeDescriptor&, ModulationRouter&) = nullptr;

    // --- Latency ------------------------------------------------------------

    // Whether a write to this param can move the live processor's reported
    // latency (Limiter's Lookahead, Saturation's Oversampling/OS Filter).
    // GraphModel::setParam then calls syncNodeLatency. Such params must be
    // stepped, so only that message-thread path ever writes them.
    bool (*paramAffectsLatency) (uint32_t paramId) = nullptr;

    // Re-reads the processor's latency-deciding params into its reported
    // latency. True when it moved, so GraphModel::syncNodeLatency rebuilds
    // the graph and latency compensation follows. Message thread only.
    bool (*syncLatency) (juce::AudioProcessor&) = nullptr;

    // --- Polling ----------------------------------------------------------

    // Reads the live processor's display state into the snapshot.
    void (*pollState) (const NodePollContext&) = nullptr;

    // --- Serialization ----------------------------------------------------

    // Project file / undo tree. saveState runs after the generic Port/Param/
    // Bus children are written; loadState after they are read back.
    void (*saveState) (const NodeDescriptor&, juce::ValueTree&) = nullptr;
    void (*loadState) (NodeDescriptor&, const juce::ValueTree&) = nullptr;

    // Bridge JSON (getGraphState). `crashed` is the sandboxed plugin's live
    // crash flag, meaningful to PluginInstance only.
    void (*writeBridgeState) (const NodeDescriptor&, juce::DynamicObject&, bool crashed) = nullptr;

    // --- Flags --------------------------------------------------------------

    // Whether a param's log taper is derived from its name. False where the
    // name says nothing trustworthy: plugin params, user-named Macro knobs.
    bool nameDerivedLogTaper = true;

    // Owns NodeDescriptor::samplePath/sampleFileName (ProjectController::loadSample).
    bool holdsSample = false;

    // Live inputs and outputs sit on separate graph nodes, so the kind may
    // sit inside a graph cycle (GraphModel's cycle validation).
    bool breaksFeedbackCycle = false;

    // Native range a Control Out port of this kind publishes.
    juce::Range<float> controlRange { -1.0f, 1.0f };

    // Per-port override of controlRange, for a kind whose Control Outs
    // differ (MidiToControl: unipolar Pitch, bipolar Bend). nullptr means
    // controlRange for every port.
    juce::Range<float> (*portControlRange) (PortId) = nullptr;

    // The one port (if any) that sums a wider source down instead of
    // truncating it, see PortDescriptor::sumsWiderSources.
    std::optional<PortId> sumsWiderSourcesPort;

    // Whether undo/redo may add or remove this kind as a delta instead of a
    // full graph rebuild (ProjectController's incremental undo path). False
    // for kinds with live side state the delta path can't restore.
    bool incrementalUndoAdd = true;
    bool incrementalUndoRemove = true;
};

// The kind's registry entry. Kinds with no entry (the Retired* slots) get
// a default-constructed one: no hooks, default flags.
[[nodiscard]] const NodeKindTraits& nodeKindTraits (NodeKind kind) noexcept;

// Bridge string <-> kind. nodeKindFromWireName only returns kinds whose
// traits set creatableByName.
[[nodiscard]] juce::String nodeKindWireName (NodeKind kind);
[[nodiscard]] std::optional<NodeKind> nodeKindFromWireName (const juce::String& name);

// --- Flag accessors, kept under their pre-registry names ----------------------

[[nodiscard]] inline bool nodeKindHoldsSample (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).holdsSample;
}

[[nodiscard]] inline bool nodeKindBreaksFeedbackCycle (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).breaksFeedbackCycle;
}

// See PortDescriptor::controlRangeMin/Max. Derived from the kind on both
// build and load rather than persisted.
[[nodiscard]] inline juce::Range<float> controlSourceRange (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).controlRange;
}

// The range one specific Control Out port publishes: the kind's
// portControlRange hook when it has one, else controlRange.
[[nodiscard]] inline juce::Range<float> controlSourceRange (NodeKind kind, PortId port) noexcept
{
    const auto& traits = nodeKindTraits (kind);
    return traits.portControlRange != nullptr ? traits.portControlRange (port) : traits.controlRange;
}

// See PortDescriptor::sumsWiderSources. Derived from kind + port id on both
// build and load rather than persisted.
[[nodiscard]] inline bool portSumsWiderSources (NodeKind kind, PortId port) noexcept
{
    const auto& p = nodeKindTraits (kind).sumsWiderSourcesPort;
    return p.has_value() && *p == port;
}

// The single-processor createProcessor hook most kinds use.
template <typename Processor>
std::unique_ptr<juce::AudioProcessor> makeNodeProcessor (const NodeDescriptor&)
{
    return std::make_unique<Processor>();
}

// The derived per-param flags shared by a fresh build and a load: name-based
// log taper (when the kind allows it), then the kind's own deriveParamFlags.
void applyDerivedParamFlags (NodeDescriptor& d);

} // namespace loom
