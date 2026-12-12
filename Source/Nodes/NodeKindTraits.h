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

/*  Node-kind registry: one NodeKindTraits per kind,
    in <Kind>Traits.cpp. Central code calls hooks
    instead of switching. Hooks may be nullptr.

    New kind: write Traits.cpp, list it in
    NodeKindRegistry.cpp and CMakeLists.txt. */

// Built per node per ~30Hz tick, message thread.
struct NodePollContext
{
    GraphModel& graph;
    NodeId id;
    const NodeDescriptor& descriptor;
    AllNodeStateSnapshot& snapshot;

    // Syncs plugin editor changes into the model.
    const std::function<void (NodeId, uint32_t, float)>& applyPluginParamChange;
};

struct NodeKindTraits
{
    NodeKind kind {};

    // Matches types.ts NodeKind. nullptr means "unknown".
    const char* wireName = nullptr;

    // False for kinds with dedicated creation, like Group.
    bool creatableByName = true;

    // --- Descriptor ---------------------------------------------------

    // Ports, params and defaults for a fresh node.
    void (*buildDescriptor) (NodeDescriptor&) = nullptr;

    // Runs after name-based log taper, build and load.
    void (*deriveParamFlags) (NodeDescriptor&) = nullptr;

    // --- Live processor -------------------------------------------------

    // nullptr: no processor, multi-node, or PluginHost.
    // Runs before the node joins the graph.
    std::unique_ptr<juce::AudioProcessor> (*createProcessor) (const NodeDescriptor&) = nullptr;

    // Non-param state, after the generic param restore.
    void (*restoreLiveState) (juce::AudioProcessor&, const NodeDescriptor&, ModulationRouter&) = nullptr;

    // --- Latency ------------------------------------------------------------

    // True if this param can change latency.
    // Such params must be stepped.
    bool (*paramAffectsLatency) (uint32_t paramId) = nullptr;

    // Message thread. True if latency moved: rebuild.
    // `reserve`: report the worst case, pad internally.
    // Set while an automation lane drives a latency param.
    bool (*syncLatency) (juce::AudioProcessor&, bool reserve) = nullptr;

    // --- Polling ----------------------------------------------------------

    // Reads display state into the snapshot.
    void (*pollState) (const NodePollContext&) = nullptr;

    // --- Serialization ----------------------------------------------------

    // Runs around the generic Port/Param/Bus children.
    void (*saveState) (const NodeDescriptor&, juce::ValueTree&) = nullptr;
    void (*loadState) (NodeDescriptor&, const juce::ValueTree&) = nullptr;

    // `crashed` applies to PluginInstance only.
    void (*writeBridgeState) (const NodeDescriptor&, juce::DynamicObject&, bool crashed) = nullptr;

    // --- Flags --------------------------------------------------------------

    // False where names mislead: plugin and Macro params.
    bool nameDerivedLogTaper = true;

    // Owns NodeDescriptor::samplePath/sampleFileName.
    bool holdsSample = false;

    // Split in and out nodes: may sit in cycles.
    bool breaksFeedbackCycle = false;

    // Range a Control Out publishes.
    juce::Range<float> controlRange { -1.0f, 1.0f };

    // Per-port override of controlRange.
    juce::Range<float> (*portControlRange) (PortId) = nullptr;

    // See PortDescriptor::sumsWiderSources.
    std::optional<PortId> sumsWiderSourcesPort;

    // False where incremental undo can't restore side state.
    bool incrementalUndoAdd = true;
    bool incrementalUndoRemove = true;
};

// Kinds without entries get a default one.
[[nodiscard]] const NodeKindTraits& nodeKindTraits (NodeKind kind) noexcept;

// Only creatableByName kinds are returned. Lookup ignores case.
[[nodiscard]] juce::String nodeKindWireName (NodeKind kind);
[[nodiscard]] std::optional<NodeKind> nodeKindFromWireName (const juce::String& name);
[[nodiscard]] juce::StringArray creatableWireNames();

// --- Flag accessors ---

[[nodiscard]] inline bool nodeKindHoldsSample (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).holdsSample;
}

[[nodiscard]] inline bool nodeKindBreaksFeedbackCycle (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).breaksFeedbackCycle;
}

// Automating one makes the node reserve worst-case latency.
[[nodiscard]] inline bool nodeKindParamAffectsLatency (NodeKind kind, uint32_t paramId) noexcept
{
    const auto* hook = nodeKindTraits (kind).paramAffectsLatency;
    return hook != nullptr && hook (paramId);
}

// Derived from kind, not persisted.
[[nodiscard]] inline juce::Range<float> controlSourceRange (NodeKind kind) noexcept
{
    return nodeKindTraits (kind).controlRange;
}

// Per-port range, else controlRange.
[[nodiscard]] inline juce::Range<float> controlSourceRange (NodeKind kind, PortId port) noexcept
{
    const auto& traits = nodeKindTraits (kind);
    return traits.portControlRange != nullptr ? traits.portControlRange (port) : traits.controlRange;
}

// Derived from kind and port, not persisted.
[[nodiscard]] inline bool portSumsWiderSources (NodeKind kind, PortId port) noexcept
{
    const auto& p = nodeKindTraits (kind).sumsWiderSourcesPort;
    return p.has_value() && *p == port;
}

// createProcessor hook for single-processor kinds.
template <typename Processor>
std::unique_ptr<juce::AudioProcessor> makeNodeProcessor (const NodeDescriptor&)
{
    return std::make_unique<Processor>();
}

// Derived param flags, on build and load.
void applyDerivedParamFlags (NodeDescriptor& d);

} // namespace loom
