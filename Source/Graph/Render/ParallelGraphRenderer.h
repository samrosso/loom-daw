#pragma once

#include "AudioWorkerPool.h"
#include "RenderPlan.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <memory>
#include <unordered_set>

namespace loom::render
{

/**
    Renders a juce::AudioProcessorGraph from a RenderPlan.

    Message thread: prepare, release, topology, flags and engine.
    Plans are built and freed there only.
    So processor destructors never run on audio threads.

    Audio thread: processPass adopts new plans between passes.
    It uses a try-lock swap, like JUCE.
*/
class ParallelGraphRenderer final : private juce::Timer
{
public:
    explicit ParallelGraphRenderer (juce::AudioProcessorGraph& graph);
    ~ParallelGraphRenderer() override;

    //==========================================================================
    // Message thread.

    // Called after the graph's own, so child latencies are real.
    void prepare (double sampleRate, int blockSize);
    void release();

    // Call on every mutation. Rebuilds at once unless batching.
    void topologyChanged();

    // Nestable. Rebuilds once after the outermost batch.
    void beginBatch() noexcept { ++batchDepth; }
    void endBatch();
    [[nodiscard]] bool isBatching() const noexcept { return batchDepth > 0; }
    void markJuceRebuildDeferred() noexcept { juceRebuildDeferred = true; }

    class ScopedBatch
    {
    public:
        explicit ScopedBatch (ParallelGraphRenderer& r) noexcept : renderer (r) { renderer.beginBatch(); }
        ~ScopedBatch() { renderer.endBatch(); }
        JUCE_DECLARE_NON_COPYABLE (ScopedBatch)
    private:
        ParallelGraphRenderer& renderer;
    };

    void rebuildNow();

    // "Audio thread only" plugin flag, by node uid.
    void setAudioThreadOnly (std::uint32_t nodeUid, bool audioThreadOnly);
    void clearAudioThreadOnly();

    // Plan latency, matching JUCE's figure. 0 before any plan.
    [[nodiscard]] int getLatencySamples() const noexcept { return latencySamples.load (std::memory_order_relaxed); }

    // Delay of the audio outputs alone, for export.
    [[nodiscard]] int getOutputLatencySamples() const noexcept { return outputLatencySamples.load (std::memory_order_relaxed); }

    [[nodiscard]] bool isPrepared() const noexcept { return prepared; }

    // JUCE's figure before the last build, for tests.
    [[nodiscard]] int getJuceLatencySamples() const noexcept { return juceLatencySamples; }

    // A/B fallback: juce renders through the base processBlock.
    enum class Engine { loom, juce };
    void setEngine (Engine e) noexcept { engine.store (e, std::memory_order_relaxed); }
    [[nodiscard]] Engine getEngine() const noexcept { return engine.load (std::memory_order_relaxed); }

    // Total threads including caller. 1 renders serially.
    // Applied live, never abandoning a task.
    void setThreadCount (int threads);
    [[nodiscard]] int getThreadCount() const noexcept { return threadCount; }

    // Test-only: force parallel and shuffle scheduling.
    void setForceParallel (bool force) noexcept { forceParallel.store (force, std::memory_order_relaxed); }
    void setSchedulingShuffle (bool enabled, double maxDelayUs = 50.0);

    // On by default. Message thread, rebuilds the plan.
    // Off only for tests comparing against JUCE.
    void setMidiLatencyCompensation (bool enabled)
    {
        if (compensateMidiLatency != enabled)
        {
            compensateMidiLatency = enabled;
            topologyChanged();
        }
    }

    // Family keys of nodes rendering every Modulation block.
    // Message thread. Rebuilds on change. Set familyOf once.
    void setSubBlockFamilies (std::unordered_set<std::uint32_t> families)
    {
        if (families != subBlockFamilies)
        {
            subBlockFamilies = std::move (families);
            topologyChanged();
        }
    }
    void setFamilyFunction (std::uint32_t (*fn) (std::uint32_t)) noexcept { familyOf = fn; }

    // Test hook. Off builds unphased plans, matching JUCE.
    void setPhasingEnabled (bool enabled)
    {
        if (phasingEnabled != enabled)
        {
            phasingEnabled = enabled;
            topologyChanged();
        }
    }

    // Idle spin before sleep, default 200.
    void setSpinWindowMicroseconds (double us) { ensurePool().setSpinWindowMicroseconds (us); }

    // Test runner --render-threads=N: later renderers force parallel.
    static void setTestDefaults (int threads, bool forceParallel) noexcept;

    // Diagnostics, any thread. Ticks are monotonic high resolution.
    struct Stats
    {
        std::uint64_t serialPasses = 0, parallelPasses = 0;
        std::uint64_t phasedSegments = 0;     // segments rendered in phases
        std::int64_t parallelWallTicks = 0;   // summed wall time of parallel passes
        std::int64_t parallelTaskTicks = 0;   // summed task time inside parallel passes, every thread
        std::int64_t threadBusyTicks[AudioWorkerPool::maxThreads] {};   // 0 = calling thread
        float passWorkUs = 0.0f;   // moving average of one pass's summed task time
        int threads = 1;           // resolved thread count, caller included
        float parallelism = 1.0f;  // summed task cost over critical-path cost
    };
    void getStats (Stats& out) const noexcept;

    // Message thread: live per-task costs, costliest first.
    // Empty before the first adoption.
    struct TaskCost
    {
        float us = 0.0f;
        std::vector<std::uint32_t> uids;
        std::vector<float> nodeUs;   // per node, parallel to uids
        juce::StringArray processorNames;
    };
    void getTaskCosts (std::vector<TaskCost>& out);

    //==========================================================================
    // Audio thread, or the single thread driving the graph.
    void processPass (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept;

    /*  DESIGN NOTE, phased rendering.
        Only modulation routes need short passes.
        Cutting every node cost +51% on 7 plugins.
        Order: beginPhasedSegment, renderFinePass N times, endPhasedSegment.
        Those render pre, fine, then post nodes.
        A segment has no loop, song end or tempo point.
        LoomAudioEngine holds segment-start transport while post renders.
        False: no phases, too small, or JUCE engine.
        Audio thread only. Never allocates. */
    [[nodiscard]] bool beginPhasedSegment (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept;
    void renderFinePass (int offset, int numSamples) noexcept;
    void endPhasedSegment() noexcept;

private:
    void timerCallback() override;
    void publish (std::unique_ptr<RenderPlan> plan);
    void adoptPendingPlan() noexcept;
    void renderPlan (RenderPlan& plan, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept;
    [[nodiscard]] std::int64_t runTasks (RenderPlan& plan, const struct PassIO& io, bool parallel) noexcept;
    void sumOutputs (RenderPlan& plan, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept;
    void runPhase (RenderPhase phase, int offset, int numSamples) noexcept;
    [[nodiscard]] bool shouldRenderParallel (const RenderPlan& plan, const AudioWorkerPool* pool) const noexcept;
    void notePassWork (RenderPlan& plan, std::int64_t workTicks) noexcept;
    [[nodiscard]] static float estimateParallelism (RenderPlan& plan) noexcept;
    AudioWorkerPool& ensurePool();

    juce::AudioProcessorGraph& graph;

    // Message thread state.
    bool prepared = false;
    double preparedSampleRate = 0.0;
    int preparedBlockSize = 0;
    int batchDepth = 0;
    bool dirty = false;
    bool juceRebuildDeferred = false;
    std::unordered_set<std::uint32_t> audioThreadOnlyNodes;
    std::unordered_set<std::uint32_t> subBlockFamilies;
    std::uint32_t (*familyOf) (std::uint32_t) = nullptr;
    bool phasingEnabled = true;

    // pendingPlan is unadopted if planIsNew, else awaiting freeing.
    juce::SpinLock exchangeLock;
    std::unique_ptr<RenderPlan> pendingPlan;
    std::unique_ptr<RenderPlan> livePlan;   // audio thread
    bool planIsNew = false;

    std::atomic<int> latencySamples { 0 };
    std::atomic<int> outputLatencySamples { 0 };
    int juceLatencySamples = 0;
    std::atomic<Engine> engine { Engine::loom };

    // Created on first use, kept so audio never loses it.
    std::unique_ptr<AudioWorkerPool> pool;
    std::atomic<AudioWorkerPool*> poolForAudio { nullptr };
    int threadCount = 1;
    std::atomic<bool> forceParallel { false };
    bool compensateMidiLatency = true;   // message thread

    // Pool wakes above enterParallelUs, stays until leaveParallelUs.
    // Render thread only.
    static constexpr float enterParallelUs = 100.0f;
    static constexpr float leaveParallelUs = 70.0f;
    float passWorkUs = 0.0f;
    bool parallelMode = false;

    // Summed cost over critical path. Serial chains sit near 1.
    static constexpr float minParallelism = 1.3f;
    float parallelism = 1.0f;
    int passesUntilParallelismCheck = 0;
    const RenderPlan* parallelismPlan = nullptr;
    std::atomic<float> passWorkUsForStats { 0.0f }, parallelismForStats { 1.0f };

    // The render thread writes. Readers are relaxed.
    std::atomic<std::uint64_t> serialPasses { 0 }, parallelPasses { 0 }, phasedSegments { 0 };
    std::atomic<std::int64_t> parallelWallTicks { 0 }, serialBusyTicks { 0 };

    // Audio thread scratch, sized at prepare.
    juce::AudioBuffer<float> outputAccumulator;
    juce::MidiBuffer midiOutput, midiChunk;

    // Segment in progress. Render thread only.
    struct PhasedSegment
    {
        RenderPlan* plan = nullptr;
        juce::AudioBuffer<float>* audio = nullptr;
        juce::MidiBuffer* midi = nullptr;
        bool parallel = false;
        std::int64_t ticks = 0;
    };
    PhasedSegment segment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ParallelGraphRenderer)
};

} // namespace loom::render
