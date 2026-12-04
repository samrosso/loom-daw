#include "ParallelGraphRenderer.h"

#include "RenderPlanBuilder.h"

#include <algorithm>
#include <limits>

namespace loom::render
{

struct PassIO
{
    const juce::AudioBuffer<float>* input = nullptr;   // the pass buffer, read by audio input nodes
    const juce::MidiBuffer* midiIn = nullptr;
    juce::AudioPlayHead* playHead = nullptr;
    int numSamples = 0;

    // Phased rendering: only this phase's tasks run, and every node buffer
    // is read and written from `offset` on (a fine pass's place in the
    // segment). Unphased passes keep offset 0 and run every task.
    bool phased = false;
    RenderPhase phase = RenderPhase::pre;
    int offset = 0;
};

namespace
{
    using FVO = juce::FloatVectorOperations;

    // An exact copy, negative timestamps included: JUCE's CopyMidiBufferOp
    // assigns the whole buffer. Never allocates once `dst` has room.
    void copyAllEvents (juce::MidiBuffer& dst, const juce::MidiBuffer& src) noexcept
    {
        for (const auto meta : src)
            dst.addEvent (meta.data, meta.numBytes, meta.samplePosition);
    }

    // One node, exactly as juce::AudioProcessorGraph's NodeOp renders it:
    // gather inputs into the node's own buffer, then process in place.
    void renderNode (RenderPlan& plan, int index, const PassIO& io) noexcept
    {
        auto& n = plan.nodes[(size_t) index];
        auto& p = *n.processor;
        const int numSamples = io.numSamples;
        const int off = io.offset;   // 0 except in a fine pass

        // A bus change landed before this plan was rebuilt. Silence beats
        // reading or writing channels the buffer no longer matches.
        if (p.getTotalNumInputChannels() != n.numIns || p.getTotalNumOutputChannels() != n.numOuts)
        {
            for (auto* channel : n.channels)
                FVO::clear (channel + off, numSamples);
            n.midi.clear();
            n.ioBypassed = true;
            return;
        }

        for (int ch = 0; ch < n.numIns; ++ch)
        {
            const auto& pin = plan.pins[(size_t) (n.pinBegin + ch)];
            float* dst = n.channels[(size_t) ch] + off;
            int k = 0;

            if (pin.aliased)
            {
                const auto& s = plan.sources[(size_t) pin.sourceBegin];
                if (s.delayLine >= 0)
                    plan.delayLines[(size_t) s.delayLine].process (dst, numSamples);
                continue;
            }

            if (pin.cleared)
            {
                FVO::clear (dst, numSamples);
            }
            else
            {
                const auto& s = plan.sources[(size_t) pin.sourceBegin];
                FVO::copy (dst, plan.nodes[(size_t) s.node].channels[(size_t) s.channel] + off, numSamples);
                if (s.delayLine >= 0)
                    plan.delayLines[(size_t) s.delayLine].process (dst, numSamples);
                k = 1;
            }

            for (; k < pin.sourceCount; ++k)
            {
                const auto& s = plan.sources[(size_t) (pin.sourceBegin + k)];
                const float* src = plan.nodes[(size_t) s.node].channels[(size_t) s.channel] + off;

                if (s.delayLine < 0)
                {
                    FVO::add (dst, src, numSamples);
                }
                else
                {
                    float* tmp = plan.scratch.getWritePointer (n.scratchChannel);
                    FVO::copy (tmp, src, numSamples);
                    plan.delayLines[(size_t) s.delayLine].process (tmp, numSamples);
                    FVO::add (dst, tmp, numSamples);
                }
            }
        }

        // Output channels past the inputs. JUCE hands these over holding
        // whatever its reused buffer last held; zero is the deterministic
        // equivalent for any processor that writes its outputs.
        for (int ch = n.numIns; ch < (int) n.channels.size(); ++ch)
            FVO::clear (n.channels[(size_t) ch] + off, numSamples);

        n.midi.clear();
        for (int k = 0; k < n.midiCount; ++k)
        {
            const auto& ms = plan.midiSources[(size_t) (n.midiBegin + k)];
            const auto& srcNode = plan.nodes[(size_t) ms.node];
            const juce::MidiBuffer* src = &srcNode.midi;
            bool all = ms.allEvents;
            int start = 0, delta = 0;

            // Across phases a MIDI buffer covers a different stretch than
            // this pass: a pre node's holds the whole segment (take this
            // pass's slice), a fine node's feeding a post node was
            // collected pass by pass into midiAccum.
            if (io.phased)
            {
                if (n.phase == RenderPhase::fine && srcNode.phase == RenderPhase::pre)
                {
                    all = false;
                    start = off;
                    delta = -off;
                    if (ms.delayLine >= 0)
                    {
                        n.midiSlice.clear();
                        n.midiSlice.addEvents (*src, off, numSamples, -off);
                        src = &n.midiSlice;
                        start = delta = 0;
                    }
                }
                else if (n.phase == RenderPhase::post && srcNode.phase == RenderPhase::fine)
                {
                    src = &srcNode.midiAccum;
                }
            }

            if (ms.delayLine >= 0)
                plan.midiDelayLines[(size_t) ms.delayLine].process (*src, numSamples, n.midi);   // MIDI PDC
            else if (all)
                copyAllEvents (n.midi, *src);
            else
                n.midi.addEvents (*src, start, numSamples, delta);
        }

        if (n.hasCarriedMidi)
        {
            n.midi.addEvents (n.carriedMidi, 0, -1, 0);
            n.carriedMidi.clear();
            n.hasCarriedMidi = false;
        }

        p.setPlayHead (io.playHead);

        juce::AudioBuffer<float> view (n.channels.data(), n.viewChannels, off, numSamples);

        if (p.isSuspended())
        {
            view.clear();
            n.ioBypassed = true;
            return;
        }

        const bool bypass = n.node->isBypassed() && p.getBypassParameter() == nullptr;
        n.ioBypassed = bypass;

        switch (n.io)
        {
            case IoKind::audioIn:
                if (! bypass)
                    for (int i = juce::jmin (io.input->getNumChannels(), view.getNumChannels()); --i >= 0;)
                        view.copyFrom (i, 0, *io.input, i, off, numSamples);
                return;

            case IoKind::midiIn:
                if (! bypass)
                    n.midi.addEvents (*io.midiIn, off, numSamples, -off);
                return;

            case IoKind::audioOut:
            case IoKind::midiOut:
                return;   // summed into the pass output after the barrier, in serial order

            case IoKind::none:
                break;
        }

        const juce::ScopedLock lock (p.getCallbackLock());

        // DESIGN NOTE: checked again under the lock. suspendProcessing()
        // takes this same lock, so once it returns on the message thread no
        // render thread can be past this point unaware. The checks above run
        // unlocked: a worker preempted between them and the lock used to run
        // a plugin GraphModel had suspended, released and reshaped (bus
        // toggle, AudioLoop track add/remove) with the old channel count.
        if (p.isSuspended()
            || p.getTotalNumInputChannels() != n.numIns || p.getTotalNumOutputChannels() != n.numOuts)
        {
            view.clear();
            n.midi.clear();
            n.ioBypassed = true;
            return;
        }

        if (p.isUsingDoublePrecision())
        {
            view.clear();
            n.midi.clear();
        }
        else if (bypass)
        {
            p.processBlockBypassed (view, n.midi);
        }
        else
        {
            p.processBlock (view, n.midi);
        }
    }

    // Not a namespace-scope constant: JUCE's own tick rate is itself set
    // up by a static initializer, so reading it during static init gives 0.
    // First call is on the message thread (renderer construction).
    double microsecondsPerTick() noexcept
    {
        static const double value = 1.0e6 / (double) juce::jmax<juce::int64> (1, juce::Time::getHighResolutionTicksPerSecond());
        return value;
    }

    template <typename T>
    void bump (std::atomic<T>& counter, T by) noexcept   // single writer
    {
        counter.store (counter.load (std::memory_order_relaxed) + by, std::memory_order_relaxed);
    }

    // Renders one task and folds its time into the task's moving average
    // (one writer per pass: whichever thread ran it). Returns ticks.
    std::int64_t runTask (RenderPlan& plan, int task, const PassIO& io) noexcept
    {
        const auto& t = plan.tasks[(size_t) task];

        // A phased run walks the whole task graph so the dependency
        // counters stay those of one plan; other phases' tasks are no-ops.
        if (io.phased && t.phase != io.phase)
            return 0;

        const auto start = juce::Time::getHighResolutionTicks();
        auto nodeStart = start;

        for (int i = 0; i < t.nodeCount; ++i)
        {
            const int index = plan.taskNodes[(size_t) (t.nodeBegin + i)];
            renderNode (plan, index, io);

            if (io.phased)
            {
                auto& n = plan.nodes[(size_t) index];
                if (n.accumulateMidi)
                {
                    if (io.offset == 0)
                        n.midiAccum.clear();
                    n.midiAccum.addEvents (n.midi, 0, -1, io.offset);
                }
            }

            // Per node too, so a fused chain's cost can be pinned on one
            // member (the "PERF render" log). One extra tick read per node.
            const auto nodeEnd = juce::Time::getHighResolutionTicks();
            auto& nodeCost = plan.nodeCost[(size_t) index];
            const float nodeUs = (float) ((double) (nodeEnd - nodeStart) * microsecondsPerTick());
            nodeCost.store (nodeCost.load (std::memory_order_relaxed) * 0.9f + nodeUs * 0.1f, std::memory_order_relaxed);
            nodeStart = nodeEnd;
        }

        const auto elapsed = juce::Time::getHighResolutionTicks() - start;
        auto& cost = plan.cost[(size_t) task];
        const float us = (float) ((double) elapsed * microsecondsPerTick());
        cost.store (cost.load (std::memory_order_relaxed) * 0.9f + us * 0.1f, std::memory_order_relaxed);
        return elapsed;
    }

    struct ParallelPass
    {
        RenderPlan* plan = nullptr;
        const PassIO* io = nullptr;
    };

    std::int64_t runTaskThunk (void* context, int task, int) noexcept
    {
        auto& pass = *static_cast<ParallelPass*> (context);
        return runTask (*pass.plan, task, *pass.io);
    }

    // At adoption, on the audio thread: a compensation path whose delay is
    // unchanged keeps its contents across a rebuild instead of restarting
    // from silence. Both lists are sorted by key.
    // Same carry for MIDI delay lines, matched by key whatever their delay:
    // pending events keep their remaining wait. A line with no successor
    // (its path stopped needing compensation) would drop what it holds, Note
    // Offs included, so everything but Note Ons goes to its destination's
    // next block instead.
    void carryMidiDelayLines (RenderPlan& next, RenderPlan& previous) noexcept
    {
        auto& a = next.midiDelayLines;
        size_t i = 0;

        for (auto& old : previous.midiDelayLines)
        {
            while (i < a.size() && a[i].keyLess (old))
                ++i;

            if (i < a.size() && a[i].sameKey (old))
            {
                a[i].pending.clear();
                a[i].usedBytes = 0;
                for (const auto meta : old.pending)
                    a[i].push (meta.data, meta.numBytes, meta.samplePosition - a[i].delay);
                continue;
            }

            const auto destUid = (std::uint32_t) (old.destKey >> 32);
            const auto it = std::lower_bound (next.nodeIndexByUid.begin(), next.nodeIndexByUid.end(),
                                              std::pair<std::uint32_t, int> { destUid, std::numeric_limits<int>::min() });
            if (it == next.nodeIndexByUid.end() || it->first != destUid)
                continue;

            auto& dest = next.nodes[(size_t) it->second];
            int used = 0;
            for (const auto meta : dest.carriedMidi)
                used += meta.numBytes + MidiDelayLine::eventOverhead;

            for (const auto meta : old.pending)
            {
                const bool noteOn = meta.numBytes == 3 && (meta.data[0] & 0xF0) == 0x90 && meta.data[2] != 0;
                const int need = meta.numBytes + MidiDelayLine::eventOverhead;
                if (noteOn || used + need > 1024)
                    continue;
                dest.carriedMidi.addEvent (meta.data, meta.numBytes, 0);
                dest.hasCarriedMidi = true;
                used += need;
            }
        }
    }

    void carryDelayLines (RenderPlan& next, RenderPlan& previous) noexcept
    {
        auto& a = next.delayLines;
        auto& b = previous.delayLines;
        size_t j = 0;

        for (auto& line : a)
        {
            while (j < b.size() && b[j].keyLess (line))
                ++j;
            if (j < b.size() && b[j].sameKey (line) && b[j].delay == line.delay && b[j].ring.size() == line.ring.size())
            {
                std::copy (b[j].ring.begin(), b[j].ring.end(), line.ring.begin());
                line.readIndex = b[j].readIndex;
                line.writeIndex = b[j].writeIndex;
            }
        }
    }
}

namespace
{
    std::atomic<int> testDefaultThreads { 1 };
    std::atomic<bool> testDefaultForceParallel { false };
}

void ParallelGraphRenderer::setTestDefaults (int threads, bool force) noexcept
{
    testDefaultThreads.store (threads, std::memory_order_relaxed);
    testDefaultForceParallel.store (force, std::memory_order_relaxed);
}

ParallelGraphRenderer::ParallelGraphRenderer (juce::AudioProcessorGraph& g) : graph (g)
{
    juce::ignoreUnused (microsecondsPerTick());   // initialise the static off the audio thread

    midiOutput.ensureSize (4096);
    midiChunk.ensureSize (4096);

    if (const int threads = testDefaultThreads.load (std::memory_order_relaxed); threads > 1)
    {
        setThreadCount (threads);
        forceParallel.store (testDefaultForceParallel.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
}

ParallelGraphRenderer::~ParallelGraphRenderer()
{
    stopTimer();
    poolForAudio.store (nullptr, std::memory_order_release);
    pool.reset();
}

AudioWorkerPool& ParallelGraphRenderer::ensurePool()
{
    if (pool == nullptr)
    {
        pool = std::make_unique<AudioWorkerPool>();
        poolForAudio.store (pool.get(), std::memory_order_release);
    }
    return *pool;
}

void ParallelGraphRenderer::setThreadCount (int threads)
{
    threadCount = juce::jlimit (1, AudioWorkerPool::maxThreads, threads);

    if (threadCount > 1 || pool != nullptr)
        ensurePool().setNumWorkers (threadCount - 1);
}

void ParallelGraphRenderer::setSchedulingShuffle (bool enabled, double maxDelayUs)
{
    ensurePool().setShuffle (enabled, maxDelayUs);
}

void ParallelGraphRenderer::getStats (Stats& out) const noexcept
{
    out.serialPasses = serialPasses.load (std::memory_order_relaxed);
    out.parallelPasses = parallelPasses.load (std::memory_order_relaxed);
    out.phasedSegments = phasedSegments.load (std::memory_order_relaxed);
    out.parallelWallTicks = parallelWallTicks.load (std::memory_order_relaxed);

    const auto* p = poolForAudio.load (std::memory_order_acquire);
    out.parallelTaskTicks = 0;
    for (int i = 0; i < AudioWorkerPool::maxThreads; ++i)
    {
        out.threadBusyTicks[i] = p != nullptr ? p->getBusyTicks (i) : 0;
        out.parallelTaskTicks += out.threadBusyTicks[i];
    }
    out.threadBusyTicks[0] += serialBusyTicks.load (std::memory_order_relaxed);
    out.passWorkUs = passWorkUsForStats.load (std::memory_order_relaxed);
    out.parallelism = parallelismForStats.load (std::memory_order_relaxed);
    out.threads = p != nullptr ? p->getNumWorkers() + 1 : 1;
}

void ParallelGraphRenderer::getTaskCosts (std::vector<TaskCost>& out)
{
    out.clear();
    {
        // The audio thread only swaps livePlan under this lock (try-lock),
        // and plans are freed on this thread only, so it stays valid here.
        const juce::SpinLock::ScopedLockType lock (exchangeLock);
        const RenderPlan* plan = livePlan.get();
        if (plan == nullptr)
            return;

        out.reserve (plan->tasks.size());
        for (size_t t = 0; t < plan->tasks.size(); ++t)
        {
            const auto& task = plan->tasks[t];
            TaskCost entry;
            entry.us = plan->cost[t].load (std::memory_order_relaxed);
            for (int i = 0; i < task.nodeCount; ++i)
            {
                const auto& n = plan->nodes[(size_t) plan->taskNodes[(size_t) (task.nodeBegin + i)]];
                entry.uids.push_back (n.uid);
                entry.nodeUs.push_back (plan->nodeCost[(size_t) plan->taskNodes[(size_t) (task.nodeBegin + i)]].load (std::memory_order_relaxed));
                entry.processorNames.add (n.processor != nullptr ? n.processor->getName() : juce::String());
            }
            out.push_back (std::move (entry));
        }
    }

    std::sort (out.begin(), out.end(), [] (const TaskCost& a, const TaskCost& b) { return a.us > b.us; });
}

void ParallelGraphRenderer::prepare (double sampleRate, int blockSize)
{
    prepared = true;
    preparedSampleRate = sampleRate;
    preparedBlockSize = juce::jmax (1, blockSize);

    outputAccumulator.setSize (juce::jmax (2, graph.getTotalNumOutputChannels()), preparedBlockSize);
    outputAccumulator.clear();

    rebuildNow();

    if (! isTimerRunning() && juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        startTimer (500);
}

void ParallelGraphRenderer::release()
{
    prepared = false;
    dirty = false;
    latencySamples.store (0, std::memory_order_relaxed);
    publish (nullptr);
}

void ParallelGraphRenderer::topologyChanged()
{
    dirty = true;
    if (batchDepth == 0)
        rebuildNow();
}

void ParallelGraphRenderer::setAudioThreadOnly (std::uint32_t nodeUid, bool audioThreadOnly)
{
    const bool changed = audioThreadOnly ? audioThreadOnlyNodes.insert (nodeUid).second
                                         : audioThreadOnlyNodes.erase (nodeUid) > 0;
    if (changed)
        topologyChanged();
}

void ParallelGraphRenderer::clearAudioThreadOnly()
{
    if (audioThreadOnlyNodes.empty())
        return;
    audioThreadOnlyNodes.clear();
    topologyChanged();
}

void ParallelGraphRenderer::endBatch()
{
    jassert (batchDepth > 0);
    if (--batchDepth == 0 && dirty)
        rebuildNow();
}

void ParallelGraphRenderer::rebuildNow()
{
    dirty = false;

    if (! prepared)
        return;

    // Cost averages of whichever plan is newest, for priorities and the
    // serial threshold. The exchange lock keeps the audio thread from
    // swapping it out mid-read; it only ever try-locks, so it never waits.
    std::vector<std::pair<std::uint32_t, float>> previousCosts;
    {
        const juce::SpinLock::ScopedLockType lock (exchangeLock);
        const RenderPlan* source = (planIsNew && pendingPlan != nullptr) ? pendingPlan.get() : livePlan.get();
        if (source != nullptr)
        {
            previousCosts.reserve (source->tasks.size());
            for (size_t t = 0; t < source->tasks.size(); ++t)
                previousCosts.push_back ({ source->tasks[t].key, source->cost[t].load (std::memory_order_relaxed) });
        }
    }
    std::sort (previousCosts.begin(), previousCosts.end());

    RenderPlanBuilder::Options options;
    options.sampleRate = preparedSampleRate;
    options.blockSize = preparedBlockSize;
    options.fuseChains = true;
    options.audioThreadOnly = &audioThreadOnlyNodes;
    options.previousCosts = &previousCosts;
    options.subBlockFamilies = phasingEnabled ? &subBlockFamilies : nullptr;
    options.familyOf = familyOf;
    options.compensateMidiLatency = compensateMidiLatency;

    juceLatencySamples = graph.getLatencySamples();
    auto plan = RenderPlanBuilder::build (graph, options);
    latencySamples.store (plan->latencySamples, std::memory_order_relaxed);

    // Keep the graph's own figure in step, so anything reading
    // getLatencySamples() off the graph (the song export) sees this plan's.
    graph.setLatencySamples (plan->latencySamples);

    publish (std::move (plan));
}

void ParallelGraphRenderer::publish (std::unique_ptr<RenderPlan> plan)
{
    std::unique_ptr<RenderPlan> toFree;
    {
        const juce::SpinLock::ScopedLockType lock (exchangeLock);
        // Either a plan the audio thread never adopted, or the one it last
        // swapped out. Both are safe to free here.
        toFree = std::move (pendingPlan);
        pendingPlan = std::move (plan);
        planIsNew = true;
    }
}

void ParallelGraphRenderer::timerCallback()
{
    std::unique_ptr<RenderPlan> toFree;
    {
        const juce::SpinLock::ScopedLockType lock (exchangeLock);
        if (! planIsNew)
            toFree = std::move (pendingPlan);
    }
}

void ParallelGraphRenderer::adoptPendingPlan() noexcept
{
    const juce::SpinLock::ScopedTryLockType lock (exchangeLock);
    if (! lock.isLocked() || ! planIsNew)
        return;

    std::swap (pendingPlan, livePlan);
    planIsNew = false;

    if (livePlan != nullptr && pendingPlan != nullptr)
    {
        carryDelayLines (*livePlan, *pendingPlan);
        carryMidiDelayLines (*livePlan, *pendingPlan);
    }
}

void ParallelGraphRenderer::processPass (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept
{
    if (engine.load (std::memory_order_relaxed) == Engine::juce)
    {
        graph.juce::AudioProcessorGraph::processBlock (audio, midi);
        return;
    }

    adoptPendingPlan();

    auto* plan = livePlan.get();
    if (plan == nullptr)
    {
        audio.clear();
        midi.clear();
        return;
    }

    const int numSamples = audio.getNumSamples();

    // JUCE's own perform() splits an over-long block into prepared-size
    // chunks the same way (play head only right for the first chunk).
    if (numSamples > plan->blockSize)
    {
        for (int start = 0; start < numSamples; start += plan->blockSize)
        {
            const int size = juce::jmin (plan->blockSize, numSamples - start);
            juce::AudioBuffer<float> chunk (audio.getArrayOfWritePointers(), audio.getNumChannels(), start, size);
            midiChunk.clear();
            midiChunk.addEvents (midi, start, size, -start);
            renderPlan (*plan, chunk, midiChunk);
        }
        return;
    }

    renderPlan (*plan, audio, midi);
}

bool ParallelGraphRenderer::shouldRenderParallel (const RenderPlan& plan, const AudioWorkerPool* p) const noexcept
{
    if (p == nullptr || p->getNumWorkers() == 0)
        return false;

    const auto numTasks = plan.tasks.size();
    if (numTasks < 2 || numTasks > (size_t) AudioWorkerPool::maxTasks)
        return false;

    // A pass cheaper than waking the pool renders serially, exactly as
    // before parallelism existed. Hysteresis keeps a project hovering at
    // the threshold from flapping between modes every pass.
    return forceParallel.load (std::memory_order_relaxed) || parallelMode;
}

float ParallelGraphRenderer::estimateParallelism (RenderPlan& plan) noexcept
{
    // Longest cost-weighted path, by reverse serial order (a valid
    // topological order), against the summed cost. Allocation free.
    const int numTasks = (int) plan.tasks.size();
    float total = 0.0f, longest = 0.0f;

    for (int t = numTasks; --t >= 0;)
    {
        const auto& task = plan.tasks[(size_t) t];
        float downstream = 0.0f;
        for (int i = 0; i < task.succCount; ++i)
            downstream = juce::jmax (downstream, plan.pathScratch[(size_t) plan.successors[(size_t) (task.succBegin + i)]]);

        const float cost = plan.cost[(size_t) t].load (std::memory_order_relaxed);
        plan.pathScratch[(size_t) t] = cost + downstream;
        total += cost;
        longest = juce::jmax (longest, cost + downstream);
    }

    return longest > 0.0f ? total / longest : 1.0f;
}

void ParallelGraphRenderer::notePassWork (RenderPlan& plan, std::int64_t workTicks) noexcept
{
    const float us = (float) ((double) workTicks * microsecondsPerTick());
    passWorkUs = passWorkUs * 0.75f + us * 0.25f;   // the last few passes
    passWorkUsForStats.store (passWorkUs, std::memory_order_relaxed);

    if (&plan != parallelismPlan || --passesUntilParallelismCheck <= 0)
    {
        parallelism = estimateParallelism (plan);
        parallelismPlan = &plan;
        passesUntilParallelismCheck = 32;
        parallelismForStats.store (parallelism, std::memory_order_relaxed);
    }

    const bool worthIt = parallelism >= minParallelism;
    parallelMode = worthIt && (parallelMode ? passWorkUs > leaveParallelUs : passWorkUs > enterParallelUs);
}

std::int64_t ParallelGraphRenderer::runTasks (RenderPlan& plan, const PassIO& io, bool parallel) noexcept
{
    auto* p = poolForAudio.load (std::memory_order_acquire);
    if (parallel && p != nullptr)
    {
        ParallelPass pass { &plan, &io };
        AudioWorkerPool::PassJob job;
        job.plan = &plan;
        job.run = runTaskThunk;
        job.context = &pass;

        const int threads = p->getNumWorkers() + 1;
        std::int64_t busyBefore = 0;
        for (int i = 0; i < threads; ++i)
            busyBefore += p->getBusyTicks (i);

        const auto start = juce::Time::getHighResolutionTicks();
        p->runPass (job);
        bump (parallelWallTicks, juce::Time::getHighResolutionTicks() - start);
        bump (parallelPasses, (std::uint64_t) 1);

        // Workers' counters are written before their acq_rel decrement of
        // `remaining`, so the barrier makes this pass's figures visible.
        std::int64_t busyAfter = 0;
        for (int i = 0; i < threads; ++i)
            busyAfter += p->getBusyTicks (i);
        return busyAfter - busyBefore;
    }

    std::int64_t ticks = 0;
    for (int t = 0; t < (int) plan.tasks.size(); ++t)
        ticks += runTask (plan, t, io);

    bump (serialBusyTicks, ticks);
    bump (serialPasses, (std::uint64_t) 1);
    return ticks;
}

void ParallelGraphRenderer::sumOutputs (RenderPlan& plan, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept
{
    const int numSamples = audio.getNumSamples();

    // The pass barrier is behind us: sum the outputs exactly as JUCE's
    // AudioOutOp/MidiOutOp do, into a cleared accumulator, in serial order.
    outputAccumulator.setSize (juce::jmax (1, audio.getNumChannels()), numSamples, false, false, true);
    outputAccumulator.clear();
    midiOutput.clear();

    for (const int index : plan.audioOutNodes)
    {
        auto& n = plan.nodes[(size_t) index];
        if (n.ioBypassed)
            continue;

        juce::AudioBuffer<float> view (n.channels.data(), n.viewChannels, numSamples);
        for (int i = juce::jmin (outputAccumulator.getNumChannels(), view.getNumChannels()); --i >= 0;)
            outputAccumulator.addFrom (i, 0, view, i, 0, numSamples);
    }

    for (const int index : plan.midiOutNodes)
    {
        auto& n = plan.nodes[(size_t) index];
        if (! n.ioBypassed)
            midiOutput.addEvents (n.midi, 0, numSamples, 0);
    }

    for (int i = 0; i < audio.getNumChannels(); ++i)
        audio.copyFrom (i, 0, outputAccumulator, i, 0, numSamples);

    midi.clear();
    midi.addEvents (midiOutput, 0, numSamples, 0);
}

void ParallelGraphRenderer::renderPlan (RenderPlan& plan, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept
{
    PassIO io;
    io.input = &audio;
    io.midiIn = &midi;
    io.playHead = graph.getPlayHead();
    io.numSamples = audio.getNumSamples();

    const auto ticks = runTasks (plan, io, shouldRenderParallel (plan, poolForAudio.load (std::memory_order_acquire)));
    notePassWork (plan, ticks);
    sumOutputs (plan, audio, midi);
}

//==============================================================================
// Phased rendering.

bool ParallelGraphRenderer::beginPhasedSegment (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) noexcept
{
    segment = {};

    if (engine.load (std::memory_order_relaxed) == Engine::juce)
        return false;

    // The one adoption point of a phased segment: its fine passes must all
    // render the plan its pre phase did.
    adoptPendingPlan();

    auto* plan = livePlan.get();
    if (plan == nullptr || ! plan->phased || audio.getNumSamples() > plan->blockSize)
        return false;

    segment.plan = plan;
    segment.audio = &audio;
    segment.midi = &midi;
    segment.parallel = shouldRenderParallel (*plan, poolForAudio.load (std::memory_order_acquire));

    runPhase (RenderPhase::pre, 0, audio.getNumSamples());
    return true;
}

void ParallelGraphRenderer::renderFinePass (int offset, int numSamples) noexcept
{
    if (segment.plan != nullptr)
        runPhase (RenderPhase::fine, offset, numSamples);
}

void ParallelGraphRenderer::endPhasedSegment() noexcept
{
    if (segment.plan == nullptr)
        return;

    runPhase (RenderPhase::post, 0, segment.audio->getNumSamples());
    sumOutputs (*segment.plan, *segment.audio, *segment.midi);
    notePassWork (*segment.plan, segment.ticks);
    bump (phasedSegments, (std::uint64_t) 1);
    segment = {};
}

void ParallelGraphRenderer::runPhase (RenderPhase phase, int offset, int numSamples) noexcept
{
    auto& plan = *segment.plan;

    PassIO io;
    io.input = segment.audio;
    io.midiIn = segment.midi;
    io.playHead = graph.getPlayHead();
    io.numSamples = numSamples;
    io.phased = true;
    io.phase = phase;
    io.offset = offset;

    // A phase with one task gains nothing from waking the pool.
    const bool parallel = segment.parallel && plan.phaseTaskCount[(int) phase] >= 2;
    if (plan.phaseTaskCount[(int) phase] > 0)
        segment.ticks += runTasks (plan, io, parallel);
}

} // namespace loom::render
