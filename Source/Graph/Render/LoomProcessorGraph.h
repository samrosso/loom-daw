#pragma once

#include "ParallelGraphRenderer.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    juce::AudioProcessorGraph with Loom's renderer behind processBlock().

    Topology calls forward to the base, then rebuild synchronously.
    They hide, not override: JUCE declares them non-virtual.
    So mutate through this type, never a base reference.

    prepare, release and processBlock are real overrides.
    So base reference holders still render through Loom.
*/
class LoomProcessorGraph final : public juce::AudioProcessorGraph
{
public:
    LoomProcessorGraph() = default;
    ~LoomProcessorGraph() override = default;

    Node::Ptr addNode (std::unique_ptr<juce::AudioProcessor> processor, std::optional<NodeID> nodeId = std::nullopt,
                       UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::addNode (std::move (processor), nodeId, deferInBatch (kind));
        renderer.topologyChanged();
        return result;
    }

    Node::Ptr removeNode (NodeID id, UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::removeNode (id, deferInBatch (kind));
        renderer.topologyChanged();
        return result;
    }

    Node::Ptr removeNode (Node* node, UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::removeNode (node, deferInBatch (kind));
        renderer.topologyChanged();
        return result;
    }

    bool addConnection (const Connection& c, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::addConnection (c, deferInBatch (kind));
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool removeConnection (const Connection& c, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::removeConnection (c, deferInBatch (kind));
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool disconnectNode (NodeID id, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::disconnectNode (id, deferInBatch (kind));
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool removeIllegalConnections (UpdateKind kind = UpdateKind::sync)
    {
        const bool removed = juce::AudioProcessorGraph::removeIllegalConnections (deferInBatch (kind));
        renderer.topologyChanged();
        return removed;
    }

    // For channel or latency changes without topology calls.
    // Must run before suspendProcessing(false).
    void rebuild()
    {
        juce::AudioProcessorGraph::rebuild();
        renderer.topologyChanged();
    }

    void clear (UpdateKind kind = UpdateKind::sync)
    {
        juce::AudioProcessorGraph::clear (deferInBatch (kind));
        renderer.topologyChanged();
    }

    void prepareToPlay (double sampleRate, int blockSize) override
    {
        juce::AudioProcessorGraph::prepareToPlay (sampleRate, blockSize);
        renderer.prepare (sampleRate, blockSize);
    }

    void releaseResources() override
    {
        juce::AudioProcessorGraph::releaseResources();
        renderer.release();
    }

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        renderer.processPass (audio, midi);
    }

    using juce::AudioProcessorGraph::processBlock;   // the double overload stays JUCE's

    // JUCE's render path regardless of setting, for A/B tests.
    void processBlockWithJuceRenderer (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi)
    {
        juce::AudioProcessorGraph::processBlock (audio, midi);
    }

    [[nodiscard]] render::ParallelGraphRenderer& getRenderer() noexcept { return renderer; }
    [[nodiscard]] const render::ParallelGraphRenderer& getRenderer() const noexcept { return renderer; }

private:
    // DESIGN NOTE: JUCE's rebuild is O(graph).
    // Per-call rebuilds in a batch are quadratic.
    // The batch end runs one, before Loom's plan publishes.
    // Rebuilding prepares new nodes, so order matters.
    UpdateKind deferInBatch (UpdateKind kind) noexcept
    {
        if (kind != UpdateKind::sync || ! renderer.isBatching())
            return kind;
        renderer.markJuceRebuildDeferred();
        return UpdateKind::none;
    }

    render::ParallelGraphRenderer renderer { *this };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomProcessorGraph)
};

} // namespace loom
