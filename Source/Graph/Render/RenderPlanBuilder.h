#pragma once

#include "RenderPlan.h"

#include <unordered_set>
#include <utility>

namespace loom::render
{

/**
    Builds a RenderPlan from a juce::AudioProcessorGraph's nodes and
    connections. Message thread only; allocates freely.

    Reproduces juce::AudioProcessorGraph's RenderSequenceBuilder decisions
    one for one (serial node order, per-pin summing order, copy versus
    cleared start, latency and its delay lines), so the plan renders the
    same samples JUCE would, then adds what JUCE has no use for: the
    dependency graph and task split the parallel renderer schedules.
*/
class RenderPlanBuilder
{
public:
    struct Options
    {
        double sampleRate = 0.0;
        int blockSize = 0;

        // Phase 3: fold every linear chain (one predecessor whose only
        // successor is this node) into one task.
        bool fuseChains = true;

        // Graph node uids whose task must render on the audio thread only
        // (the "Audio thread only" plugin flag, audit item A7).
        const std::unordered_set<std::uint32_t>* audioThreadOnly = nullptr;

        // Per-task cost averages of the plan being replaced, sorted by key,
        // so the new plan's critical-path priorities and serial threshold
        // start from real numbers instead of zero.
        const std::vector<std::pair<std::uint32_t, float>>* previousCosts = nullptr;

        // Delay MIDI from faster paths to the destination's slowest input
        // (MidiDelayLine). JUCE's own graph does not, so the equivalence
        // tests turn it off.
        bool compensateMidiLatency = true;

        // Phased rendering. A node is a sub-block node when its family key
        // is in subBlockFamilies. familyOf maps a graph uid to its family
        // key: the owning NodeId for a node's hidden helpers, the uid
        // itself for a plain node, 0 for none. Null means every uid is its
        // own family. Every member of a family, and of a
        // RenderOrderingGroup, lands in one phase: they share state.
        const std::unordered_set<std::uint32_t>* subBlockFamilies = nullptr;
        std::uint32_t (*familyOf) (std::uint32_t uid) = nullptr;
    };

    [[nodiscard]] static std::unique_ptr<RenderPlan> build (const juce::AudioProcessorGraph& graph,
                                                            const Options& options);

    // JUCE's serial node order (RenderSequenceBuilder::createOrderedNodeList),
    // as indices into graph.getNodes(). Exposed for tests.
    [[nodiscard]] static std::vector<int> juceOrder (const juce::AudioProcessorGraph& graph);
};

} // namespace loom::render
