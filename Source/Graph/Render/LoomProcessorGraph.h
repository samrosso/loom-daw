#pragma once

#include "ParallelGraphRenderer.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom
{

/**
    juce::AudioProcessorGraph with Loom's own renderer behind processBlock()
    (the removed spec 2026-11-09-parallel-audio-graph-design (git history)).

    The graph stays the node container and the source of topology. Each
    topology call below forwards to the base class, then tells the
    renderer, so the render plan is rebuilt synchronously before the call
    returns. These hide rather than override (JUCE declares none of them
    virtual), which is why GraphModel holds and hands out this type, never
    a plain juce::AudioProcessorGraph&, for anything that mutates.

    prepareToPlay/releaseResources/processBlock are real overrides, so code
    holding a juce::AudioProcessorGraph& (LoomAudioEngine, SongExporter)
    reaches the Loom renderer without knowing it exists.
*/
class LoomProcessorGraph final : public juce::AudioProcessorGraph
{
public:
    LoomProcessorGraph() = default;
    ~LoomProcessorGraph() override = default;

    Node::Ptr addNode (std::unique_ptr<juce::AudioProcessor> processor, std::optional<NodeID> nodeId = std::nullopt,
                       UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::addNode (std::move (processor), nodeId, kind);
        renderer.topologyChanged();
        return result;
    }

    Node::Ptr removeNode (NodeID id, UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::removeNode (id, kind);
        renderer.topologyChanged();
        return result;
    }

    Node::Ptr removeNode (Node* node, UpdateKind kind = UpdateKind::sync)
    {
        auto result = juce::AudioProcessorGraph::removeNode (node, kind);
        renderer.topologyChanged();
        return result;
    }

    bool addConnection (const Connection& c, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::addConnection (c, kind);
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool removeConnection (const Connection& c, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::removeConnection (c, kind);
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool disconnectNode (NodeID id, UpdateKind kind = UpdateKind::sync)
    {
        const bool ok = juce::AudioProcessorGraph::disconnectNode (id, kind);
        if (ok)
            renderer.topologyChanged();
        return ok;
    }

    bool removeIllegalConnections (UpdateKind kind = UpdateKind::sync)
    {
        const bool removed = juce::AudioProcessorGraph::removeIllegalConnections (kind);
        renderer.topologyChanged();
        return removed;
    }

    // Channel counts or latencies changed without a topology call (a bus
    // toggle, an AudioLoop track). Must run before suspendProcessing(false).
    void rebuild()
    {
        juce::AudioProcessorGraph::rebuild();
        renderer.topologyChanged();
    }

    void clear (UpdateKind kind = UpdateKind::sync)
    {
        juce::AudioProcessorGraph::clear (kind);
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

    // The JUCE render path regardless of the engine setting, for A/B tests.
    void processBlockWithJuceRenderer (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi)
    {
        juce::AudioProcessorGraph::processBlock (audio, midi);
    }

    [[nodiscard]] render::ParallelGraphRenderer& getRenderer() noexcept { return renderer; }
    [[nodiscard]] const render::ParallelGraphRenderer& getRenderer() const noexcept { return renderer; }

private:
    render::ParallelGraphRenderer renderer { *this };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoomProcessorGraph)
};

} // namespace loom
