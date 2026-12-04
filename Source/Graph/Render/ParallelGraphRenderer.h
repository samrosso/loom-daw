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
    Loom's own render path for a juce::AudioProcessorGraph (the removed spec 2026-11-09-parallel-audio-graph-design (git history)). The graph stays the
    node container and the source of topology; this class turns it into a
    RenderPlan and renders passes from that plan.

    Threading:
      - Message thread: prepare/release, topologyChanged/batches, the
        audio-thread-only flags, the engine switch. Plans are built and
        freed here only, so a processor's last reference (and its
        destructor) never drops on an audio thread.
      - Audio thread: processPass. Adopts the newest published plan at the
        top of a pass, never inside one, through the same try-lock swap
        juce::AudioProcessorGraph's own RenderSequenceExchange uses.

    LoomProcessorGraph owns one of these and routes its processBlock() here,
    so every existing caller of graph.processBlock() (the device callback,
    the song export, the unit tests) renders through it unchanged.
*/
class ParallelGraphRenderer final : private juce::Timer
{
public:
    explicit ParallelGraphRenderer (juce::AudioProcessorGraph& graph);
    ~ParallelGraphRenderer() override;

    //==========================================================================
    // Message thread.

    // Mirrors the graph's own prepareToPlay/releaseResources: called right
    // after them by LoomProcessorGraph, so every child is already prepared
    // (and reports its real latency) when the plan is built.
    void prepare (double sampleRate, int blockSize);
    void release();

    // Every live-graph mutation calls this. Rebuilds immediately unless a
    // batch is open, mirroring JUCE's own synchronous rebuild on the
    // message thread, so a stale plan never outlives the call that made it
    // stale.
    void topologyChanged();

    // Defers rebuilds until the outermost batch closes: a project load
    // builds one plan, not one per node and connection. Nestable.
    void beginBatch() noexcept { ++batchDepth; }
    void endBatch();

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

    // The "Audio thread only" plugin flag (audit item A7), by graph node
    // uid. The node's task goes to the queue only the audio thread drains.
    void setAudioThreadOnly (std::uint32_t nodeUid, bool audioThreadOnly);
    void clearAudioThreadOnly();

    // The plan's rolled-up latency, the same figure JUCE's own builder
    // computes (Phase 1 verifies they agree). 0 before the first plan.
    [[nodiscard]] int getLatencySamples() const noexcept { return latencySamples.load (std::memory_order_relaxed); }
    [[nodiscard]] bool isPrepared() const noexcept { return prepared; }

    // What JUCE's own builder reported just before the last plan build
    // overwrote the graph's figure. Tests compare it with the plan's.
    [[nodiscard]] int getJuceLatencySamples() const noexcept { return juceLatencySamples; }

    // Hidden A/B fallback (open question 2: kept). juce renders through
    // juce::AudioProcessorGraph's own processBlock instead.
    enum class Engine { loom, juce };
    void setEngine (Engine e) noexcept { engine.store (e, std::memory_order_relaxed); }
    [[nodiscard]] Engine getEngine() const noexcept { return engine.load (std::memory_order_relaxed); }

    // Total render threads, the calling (audio) thread included. 1 = off,
    // render serially on the calling thread. Applied live: workers start or
    // stop here, between or even during passes, never abandoning a task.
    void setThreadCount (int threads);
    [[nodiscard]] int getThreadCount() const noexcept { return threadCount; }

    // Test-only: parallel even when the serial threshold says not to, and
    // the pool's scheduling shuffle (random order and per-task delays).
    void setForceParallel (bool force) noexcept { forceParallel.store (force, std::memory_order_relaxed); }
    void setSchedulingShuffle (bool enabled, double maxDelayUs = 50.0);

    // MIDI latency compensation (RenderPlan.h's MidiDelayLine), on by
    // default. Message thread; rebuilds the plan. Off only where a test
    // compares against juce::AudioProcessorGraph, which has none.
    void setMidiLatencyCompensation (bool enabled)
    {
        if (compensateMidiLatency != enabled)
        {
            compensateMidiLatency = enabled;
            topologyChanged();
        }
    }

    // Phased rendering: the family keys (RenderPlanBuilder::Options) of the
    // nodes that must render once per Modulation block. Message thread;
    // rebuilds the plan only when the set changed. familyOf is set once.
    void setSubBlockFamilies (std::unordered_set<std::uint32_t> families)
    {
        if (families != subBlockFamilies)
        {
            subBlockFamilies = std::move (families);
            topologyChanged();
        }
    }
    void setFamilyFunction (std::uint32_t (*fn) (std::uint32_t)) noexcept { familyOf = fn; }

    // Test hook, on by default: off builds unphased plans whatever the
    // sub-block families, for the tests that compare against JUCE's own
    // renderer, which cuts every node at every pass.
    void setPhasingEnabled (bool enabled)
    {
        if (phasingEnabled != enabled)
        {
            phasingEnabled = enabled;
            topologyChanged();
        }
    }

    // How long idle workers spin after a pass before sleeping (default 200).
    void setSpinWindowMicroseconds (double us) { ensurePool().setSpinWindowMicroseconds (us); }

    // Test runner only (--render-threads=N): every renderer constructed
    // afterwards starts at this thread count and forced parallel.
    static void setTestDefaults (int threads, bool forceParallel) noexcept;

    // Diagnostics, read from any thread (DebugOverlay polls these).
    // Ticks are juce::Time high-resolution ticks, all monotonic.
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

    // Message thread: the live plan's per-task cost averages, costliest
    // first, with the graph uids of the nodes each task renders (a fused
    // chain lists several). Empty before the first pass adopts a plan.
    struct TaskCost
    {
        float us = 0.0f;
        std::vector<std::uint32_t> uids;
        std::vector<float> nodeUs;   // per node, parallel to uids
        juce::StringArray processorNames;
    };
    void getTaskCosts (std::vector<TaskCost>& out);

    //==========================================================================
    // Audio thread (or whichever single thread drives the graph).
    void processPass (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept;

    /*  DESIGN NOTE, phased rendering. The Modulation block splits a device
        callback into short passes so a modulation route reaches its target
        on time. Only route targets and sources need that; rendering every
        other node per sub-block too costs real CPU in hosted plugins (the
        --bench-subblock figures: a 7-plugin chain +51% at 512/128). So a
        segment (a callback stretch with no loop, song end or tempo point
        inside) renders as:

          beginPhasedSegment   adopts the plan, renders every pre node over
                               the whole segment
          renderFinePass x N   renders the fine nodes over one sub-block,
                               at its offset in the same node buffers
          endPhasedSegment     renders every post node over the whole
                               segment and sums the outputs into `audio`

        A coarse node therefore sees exactly the blocks it would with the
        Modulation block off. The caller (LoomAudioEngine::renderGraphPasses)
        moves the transport and delivers modulation between fine passes,
        and holds the transport's segment-start view while post renders.

        beginPhasedSegment returns false, rendering nothing, when the live
        plan has no phases, is too small for the segment, or the JUCE
        engine is selected. The caller then renders the old way.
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
    std::unordered_set<std::uint32_t> audioThreadOnlyNodes;
    std::unordered_set<std::uint32_t> subBlockFamilies;
    std::uint32_t (*familyOf) (std::uint32_t) = nullptr;
    bool phasingEnabled = true;

    // Plan exchange (RenderSequenceExchange's shape). pendingPlan is either
    // a published plan the audio thread has not adopted yet (planIsNew) or
    // the plan it most recently swapped out, waiting to be freed here.
    juce::SpinLock exchangeLock;
    std::unique_ptr<RenderPlan> pendingPlan;
    std::unique_ptr<RenderPlan> livePlan;   // audio thread
    bool planIsNew = false;

    std::atomic<int> latencySamples { 0 };
    int juceLatencySamples = 0;
    std::atomic<Engine> engine { Engine::loom };

    // Worker pool: created on the first setThreadCount above 1, kept until
    // destruction so the audio thread never sees it disappear.
    std::unique_ptr<AudioWorkerPool> pool;
    std::atomic<AudioWorkerPool*> poolForAudio { nullptr };
    int threadCount = 1;
    std::atomic<bool> forceParallel { false };
    bool compensateMidiLatency = true;   // message thread

    // Serial threshold (Phase 3): the summed task time of the last few
    // passes. Above enterParallelUs the pool wakes; it stays in use until
    // the figure falls under leaveParallelUs. Render thread only.
    static constexpr float enterParallelUs = 100.0f;
    static constexpr float leaveParallelUs = 70.0f;
    float passWorkUs = 0.0f;
    bool parallelMode = false;

    // Summed task cost over the critical path's cost, from the moving
    // averages, refreshed every few passes. A long serial chain sits near
    // 1, where waking the pool buys nothing but overhead.
    static constexpr float minParallelism = 1.3f;
    float parallelism = 1.0f;
    int passesUntilParallelismCheck = 0;
    const RenderPlan* parallelismPlan = nullptr;
    std::atomic<float> passWorkUsForStats { 0.0f }, parallelismForStats { 1.0f };

    // Single writer (the render thread), relaxed readers.
    std::atomic<std::uint64_t> serialPasses { 0 }, parallelPasses { 0 }, phasedSegments { 0 };
    std::atomic<std::int64_t> parallelWallTicks { 0 }, serialBusyTicks { 0 };

    // Audio thread scratch, sized at prepare.
    juce::AudioBuffer<float> outputAccumulator;
    juce::MidiBuffer midiOutput, midiChunk;

    // The phased segment in progress, between beginPhasedSegment and
    // endPhasedSegment. Render thread only.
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
