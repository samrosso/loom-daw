#pragma once

#include "RenderPlan.h"

#include <unordered_set>
#include <utility>

namespace loom::render
{

/**
    Builds a RenderPlan. Message thread, allocates freely.

    Reproduces JUCE's RenderSequenceBuilder decisions exactly.
    So samples match. Then adds the parallel task graph.
*/
class RenderPlanBuilder
{
public:
    struct Options
    {
        double sampleRate = 0.0;
        int blockSize = 0;

        // Fold linear chains into one task.
        bool fuseChains = true;

        // Uids with the "Audio thread only" plugin flag.
        const std::unordered_set<std::uint32_t>* audioThreadOnly = nullptr;

        // Seeds priorities and serial threshold with real costs.
        const std::vector<std::pair<std::uint32_t, float>>* previousCosts = nullptr;

        // JUCE doesn't, so equivalence tests turn it off.
        bool compensateMidiLatency = true;

        // familyOf maps uid to family key. 0 is none.
        // Null: every uid is its own family.
        // Families and ordering groups share one phase.
        const std::unordered_set<std::uint32_t>* subBlockFamilies = nullptr;
        std::uint32_t (*familyOf) (std::uint32_t uid) = nullptr;
    };

    [[nodiscard]] static std::unique_ptr<RenderPlan> build (const juce::AudioProcessorGraph& graph,
                                                            const Options& options);

    // JUCE's serial order as graph.getNodes() indices. For tests.
    [[nodiscard]] static std::vector<int> juceOrder (const juce::AudioProcessorGraph& graph);
};

} // namespace loom::render
