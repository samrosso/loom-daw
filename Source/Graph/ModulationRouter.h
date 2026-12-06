#pragma once

#include "AutomationCurve.h"
#include "GraphTypes.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <unordered_map>

namespace loom
{

class ParameterizedNode;

/**
    RT-safe, additive modulation delivery, once per block.
    Routes: lock-free triple buffer with exchange().
    Round-robin slots crashed under rapid publishes.

    Node::Ptr keeps route targets alive.
    Value cells are router-owned and never freed.

    Delivery extrapolates one block to hide latency.
    Varying or High-quality routes run per sample.
    Others use one setParamValue() per block.
*/

// A source's per-sample output for the last block.
// A fast LFO can't be rebuilt from block ends.
// Plain, non-atomic: writer and reader run sequentially
// on the audio thread. Router-owned, never freed.
struct SourceValueBlock
{
    // Fixed capacity, so the audio thread never allocates.
    static constexpr int maxSamples = 8192;

    std::array<float, maxSamples> samples {};
    int numSamples = 0;   // valid count; 0 = never published.

    // Previous block, for extrapolation. Audio thread only.
    // previousNumSamples 0 means no history yet.
    std::array<float, maxSamples> previousSamples {};
    int previousNumSamples = 0;

    // False for event-driven step sources like MidiToControl.
    // Extrapolation would double their steps.
    bool extrapolate = true;

    // Final sample, 0 if never published.
    float last() const noexcept { return numSamples > 0 ? samples[(size_t) numSamples - 1] : 0.0f; }
};

// Exactly one pointer set. Resolved on the message thread,
// then cached in routes.
struct ResolvedParamTarget
{
    ParameterizedNode* nativeTarget = nullptr;
    uint32_t nativeParamId = 0;
    juce::AudioProcessorParameter* pluginTarget = nullptr;

    // ParameterizedNode::wantsRamp, resolved once. Plugins are false.
    bool wantsRamp = false;
};

// Native ParameterizedNode or plugin parameter for `paramId`.
// Both null if it doesn't resolve.
[[nodiscard]] ResolvedParamTarget resolveParamTarget (juce::AudioProcessor& processor, uint32_t paramId);

// Writes `value` to the resolved target. Any thread.
void applyResolvedValue (const ResolvedParamTarget& target, float value);

// Value to knob-sweep fraction, matching Knob.tsx.
// Automation curves are stored in this space.
[[nodiscard]] float paramValueToFraction (float value, juce::Range<float> range, bool logarithmic) noexcept;

// Inverse of paramValueToFraction.
[[nodiscard]] float paramFractionToValue (float fraction, juce::Range<float> range, bool logarithmic) noexcept;

// Shared depth math, also used by automation recording.
// Log targets sum in fraction space.
// Bipolar is halved; unipolar maps to [0, 1].
[[nodiscard]] float modulationContribution (float sourceSample, float amount, bool unipolar, juce::Range<float> sourceRange,
                                            juce::Range<float> targetRange, bool logarithmic) noexcept;

// Adds `sum` to `base`, clamped to `range`.
[[nodiscard]] float applyModulationSum (float base, float sum, juce::Range<float> range, bool logarithmic) noexcept;

struct ModulationRoute
{
    // Keeps the target processor alive while published.
    juce::AudioProcessorGraph::Node::Ptr targetNode;
    ResolvedParamTarget target;

    // Router-owned cells, never processor memory.
    const SourceValueBlock* sourceValue = nullptr;   // the source's per-sample output.
    std::atomic<float>* baseValue = nullptr;             // the target's knob value.

    // Post-clamp value for the UI to poll.
    // Reading plugins back couldn't tell who wrote.
    std::atomic<float>* liveValue = nullptr;

    float amount = 0.0f;              // bipolar depth, fraction of target range.

    // Source Quality = High: always resolve per sample.
    bool forcePerSample = false;

    // Live-edit override for `amount`, avoiding republishes.
    // Only for real Control edges.
    std::atomic<float>* amountCell = nullptr;

    // This route's contribution in fraction space, for visualizers.
    // Unlike amountCell, it swings with the source.
    // Real Control edges only.
    std::atomic<float>* contributionCell = nullptr;

    juce::Range<float> targetRange;   // clamps the summed result.

    // Log targets sum in fraction space, see ParamDescriptor::logarithmic.
    bool logarithmic = false;

    // See Edge::unipolar.
    bool unipolar = false;

    // Source's native range, read only when unipolar.
    juce::Range<float> sourceRange { -1.0f, 1.0f };

    // MIDI routes only. deliverBlock() refreshes the sample
    // from midiHeldValue. The non-const block pointer exists
    // since sourceValue is const.
    const std::atomic<float>* midiHeldValue = nullptr;
    SourceValueBlock* midiSourceValueBlockForRefresh = nullptr;
};

// One automated param. The curve replaces the base value.
// Edges and MIDI mappings still add on top.
// Gaps, stop and detach use the knob.
struct AutomationRoute
{
    juce::AudioProcessorGraph::Node::Ptr targetNode;   // keeps the target alive.
    ResolvedParamTarget target;
    std::atomic<float>* baseValue = nullptr;            // knob value, used outside clips.
    std::atomic<float>* liveValue = nullptr;            // UI readout, shared with ModulationRoute.
    juce::Range<float> targetRange;
    bool logarithmic = false;

    // Native stepped params snap to whole steps, once per block.
    bool stepped = false;

    // False after a live knob move, until Stop/Resume.
    bool attached = true;

    // DESIGN NOTE: the audio thread never copies or releases this.
    // publish() drops last references on the message thread.
    std::shared_ptr<const AutomationCurve> curve;
};

// Position after the rendered pass, so automation isn't late.
struct AutomationClock
{
    bool playing = false;
    double ppq = 0.0;
    double beatsPerSample = 0.0;
    int numSamples = 0;   // length of the next pass.
};

struct ModulationSnapshot
{
    // Bounded so deliverBlock() never allocates.
    static constexpr int maxRoutes = 64;
    std::array<ModulationRoute, maxRoutes> routes;
    int count = 0;

    // One per automation lane: arrangementLimits::maxAutomationLanes.
    static constexpr int maxAutomations = 32;
    std::array<AutomationRoute, maxAutomations> automations;
    int automationCount = 0;
};

class ModulationRouter
{
public:
    ModulationRouter() = default;

    // Message thread. Publishes the whole route table.
    // May fire many times a second during drags.
    // Exchanges its buffer with the spare slot.
    void publish (ModulationSnapshot next);

    // Audio thread, after graph.processBlock(). Wait-free.
    // Sums routes sharing a target before writing.
    // The no-argument form is a stopped clock.
    void deliverBlock() noexcept { deliverBlock (AutomationClock {}); }
    void deliverBlock (const AutomationClock& clock) noexcept;

    // Audio thread. New routes apply next callback.
    [[nodiscard]] bool hasRoutesOnAudioThread() const noexcept
    {
        const auto& slot = slots[(size_t) readSlot];
        return slot.count > 0 || slot.automationCount > 0;
    }

    // Message thread: stable cell, created on demand.
    // Keyed by port, since nodes may have several.
    [[nodiscard]] std::atomic<float>* getOrCreateBaseValueCell (NodeId nodeId, uint32_t paramId);

    // Live amount per edge, avoiding snapshot rebuilds.
    // Never freed; EdgeIds are never reused.
    [[nodiscard]] std::atomic<float>* getOrCreateEdgeAmountCell (EdgeId edgeId);

    // Same contract, for ModulationRoute::contributionCell.
    [[nodiscard]] std::atomic<float>* getOrCreateEdgeContributionCell (EdgeId edgeId);
    [[nodiscard]] SourceValueBlock* getOrCreateSourceValueCell (NodeId nodeId, PortId portId);

    // Same contract, for ModulationRoute::liveValue.
    [[nodiscard]] std::atomic<float>* getOrCreateLiveValueCell (NodeId nodeId, uint32_t paramId);

    // MIDI mapping value cell, keyed by mapping id.
    // Written on the message thread, so atomic.
    // SourceValueBlock is non-atomic, audio-thread only.
    // deliverBlock() copies this into one each block.
    [[nodiscard]] std::atomic<float>* getOrCreateMidiHeldValueCell (uint32_t mappingId);

    // The audio-side block for a MIDI mapping.
    [[nodiscard]] SourceValueBlock* getOrCreateMidiSourceValueBlock (uint32_t mappingId);

    // Non-creating read for UI polling.
    [[nodiscard]] std::optional<float> tryGetLiveValue (NodeId nodeId, uint32_t paramId) const;

    // Non-creating read of an edge's contribution.
    [[nodiscard]] std::optional<float> tryGetEdgeContribution (EdgeId edgeId) const;

private:
    // Triple buffer: writer's, reader's and a shared spare.
    std::array<ModulationSnapshot, 3> slots;

    // Packed [index:2][dirty:1] for the spare slot.
    // Only exchanged, which keeps the handoff atomic.
    static constexpr uint8_t dirtyBit = 0b001;
    static constexpr int indexShift = 1;
    std::atomic<uint8_t> spareSlotState { 0u };   // slot 0, clean; writer starts 1, reader 2.

    int writeSlot = 1;   // message-thread only.
    int readSlot = 2;    // audio-thread only.

    // Node id plus a param or port id.
    struct ParamKey
    {
        NodeId nodeId;
        uint32_t paramId;
        bool operator== (const ParamKey& other) const noexcept
        {
            return nodeId == other.nodeId && paramId == other.paramId;
        }
    };

    struct ParamKeyHash
    {
        size_t operator() (const ParamKey& k) const noexcept
        {
            return std::hash<NodeId>{} (k.nodeId) ^ (std::hash<uint32_t>{} (k.paramId) << 1);
        }
    };

    std::unordered_map<ParamKey, std::unique_ptr<std::atomic<float>>, ParamKeyHash> baseValueCells;
    std::unordered_map<EdgeId, std::unique_ptr<std::atomic<float>>> edgeAmountCells;
    std::unordered_map<EdgeId, std::unique_ptr<std::atomic<float>>> edgeContributionCells;
    std::unordered_map<ParamKey, std::unique_ptr<SourceValueBlock>, ParamKeyHash> sourceValueCells;
    std::unordered_map<ParamKey, std::unique_ptr<std::atomic<float>>, ParamKeyHash> liveValueCells;

    // MIDI mapping cells, never freed.
    struct MidiSourceCell
    {
        std::atomic<float> heldValue { 0.0f };   // message-thread writes.
        SourceValueBlock block;                    // audio thread, refreshed each block.
    };
    [[nodiscard]] MidiSourceCell& getOrCreateMidiSourceCell (uint32_t mappingId);
    std::unordered_map<uint32_t, std::unique_ptr<MidiSourceCell>> midiSourceCells;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ModulationRouter)
};

} // namespace loom
