#include "AudioWorkerPool.h"

#include "../../App/RealtimeThreadPriority.h"

#include <emmintrin.h>

namespace loom::render
{

namespace
{
    inline void cpuPause() noexcept { _mm_pause(); }

    inline std::uint32_t nextRandom (std::uint32_t& state) noexcept
    {
        // xorshift32: cheap, allocation-free, good enough to scramble order.
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    inline std::int64_t now() noexcept { return juce::Time::getHighResolutionTicks(); }

    void spinFor (std::int64_t ticks) noexcept
    {
        const auto until = now() + ticks;
        while (now() < until)
            cpuPause();
    }
}

class AudioWorkerPool::Worker final : public juce::Thread
{
public:
    Worker (AudioWorkerPool& p, int i) : juce::Thread ("Loom render worker " + juce::String (i)), pool (p), index (i) {}

    void run() override { pool.workerLoop (*this); }

    AudioWorkerPool& pool;
    const int index;
    std::atomic<bool> stopping { false };
};

AudioWorkerPool::AudioWorkerPool()
{
    for (auto* q : { &mainQueue, &audioQueue })
    {
        q->slots = std::make_unique<std::atomic<std::uint64_t>[]> ((size_t) maxTasks);
        for (int i = 0; i < maxTasks; ++i)
            q->slots[(size_t) i].store (0, std::memory_order_relaxed);
    }

    shuffleScratch = std::make_unique<int[]> ((size_t) maxTasks);
    setSpinWindowMicroseconds (200.0);   // Phase 3 sweep: 200 us beat 50 us by ~10%, 1000 us added nothing
}

AudioWorkerPool::~AudioWorkerPool()
{
    setNumWorkers (0);
}

void AudioWorkerPool::setSpinWindowMicroseconds (double us) noexcept
{
    spinWindowTicks.store ((std::int64_t) ((double) juce::Time::getHighResolutionTicksPerSecond() * us / 1.0e6),
                           std::memory_order_relaxed);
}

void AudioWorkerPool::setShuffle (bool enabled, double maxDelayUs) noexcept
{
    shuffleMaxDelayTicks.store ((std::int64_t) ((double) juce::Time::getHighResolutionTicksPerSecond() * maxDelayUs / 1.0e6),
                                std::memory_order_relaxed);
    shuffle.store (enabled, std::memory_order_relaxed);
}

void AudioWorkerPool::wakeAll() noexcept
{
    wakeWord.fetch_add (1, std::memory_order_seq_cst);
    wakeWord.notify_all();
}

void AudioWorkerPool::setNumWorkers (int requested)
{
    requested = juce::jlimit (0, maxThreads - 1, requested);
    if (requested < numWorkers)
        activeWorkers.store (requested, std::memory_order_relaxed);

    while (numWorkers > requested)
    {
        auto& worker = workers[(size_t) numWorkers];
        worker->stopping.store (true, std::memory_order_relaxed);
        wakeAll();
        // Finishes the task chain it holds first; the caller covers the rest.
        worker->stopThread (5000);
        worker.reset();
        --numWorkers;
    }

    while (numWorkers < requested)
    {
        ++numWorkers;
        auto& worker = workers[(size_t) numWorkers];
        worker = std::make_unique<Worker> (*this, numWorkers);
        worker->startThread (juce::Thread::Priority::highest);
    }

    activeWorkers.store (numWorkers, std::memory_order_relaxed);
}

void AudioWorkerPool::push (Queue& q, int task, std::uint32_t epoch) noexcept
{
    const auto index = (std::uint32_t) q.write.fetch_add (1, std::memory_order_acq_rel);
    jassert (index < (std::uint32_t) maxTasks);
    q.slots[(size_t) index].store (((std::uint64_t) epoch << 32) | (std::uint32_t) task, std::memory_order_release);
}

int AudioWorkerPool::pop (Queue& q, std::uint32_t epoch) noexcept
{
    for (;;)
    {
        auto r = q.read.load (std::memory_order_acquire);
        if ((std::uint32_t) (r >> 32) != epoch)
            return -2;

        const auto w = q.write.load (std::memory_order_acquire);
        if ((std::uint32_t) (w >> 32) != epoch)
            return -2;

        const auto index = (std::uint32_t) r;
        if (index >= (std::uint32_t) w)
            return -1;

        // Reserved by a pusher but not written yet: empty for now.
        const auto v = q.slots[(size_t) index].load (std::memory_order_acquire);
        if ((std::uint32_t) (v >> 32) != epoch)
            return -1;

        if (q.read.compare_exchange_weak (r, r + 1, std::memory_order_acq_rel, std::memory_order_relaxed))
            return (int) (std::uint32_t) v;
    }
}

void AudioWorkerPool::runChain (int task, std::uint32_t epoch, int thread, bool isCaller, std::uint32_t& rng) noexcept
{
    // Safe: this thread holds an unfinished task of `epoch`, so the pass,
    // and with it the job and its plan, cannot have ended.
    const auto* job = currentJob.load (std::memory_order_acquire);
    const auto& plan = *job->plan;
    const bool shuffled = shuffle.load (std::memory_order_relaxed);

    const auto queueFor = [&] (int t) -> Queue& { return plan.tasks[(size_t) t].audioThreadOnly ? audioQueue : mainQueue; };

    while (task >= 0)
    {
        if (shuffled)
            if (const auto maxDelay = shuffleMaxDelayTicks.load (std::memory_order_relaxed); maxDelay > 0)
                spinFor ((std::int64_t) (nextRandom (rng) % (std::uint32_t) juce::jmax<std::int64_t> (1, maxDelay)));

        const auto ticks = job->run (job->context, task, thread);
        auto& counter = busy[(size_t) thread].ticks;
        counter.store (counter.load (std::memory_order_relaxed) + ticks, std::memory_order_relaxed);

        const auto& t = plan.tasks[(size_t) task];
        int next = -1;

        for (int i = 0; i < t.succCount; ++i)
        {
            const int s = plan.successors[(size_t) (t.succBegin + i)];
            if (plan.pending[(size_t) s].fetch_sub (1, std::memory_order_acq_rel) != 1)
                continue;

            // This thread dropped it to zero, so it owns it: run it next
            // (a chain never bounces between cores) or queue it.
            const bool runnableHere = isCaller || ! plan.tasks[(size_t) s].audioThreadOnly;
            if (shuffled || ! runnableHere)
            {
                push (queueFor (s), s, epoch);
            }
            else if (next < 0)
            {
                next = s;
            }
            else if (plan.tasks[(size_t) s].priority > plan.tasks[(size_t) next].priority)
            {
                push (queueFor (next), next, epoch);
                next = s;
            }
            else
            {
                push (queueFor (s), s, epoch);
            }
        }

        remaining.fetch_sub (1, std::memory_order_acq_rel);
        task = next;
    }
}

void AudioWorkerPool::participate (std::uint32_t epoch, int thread, std::uint32_t& rng) noexcept
{
    auto& self = *workers[(size_t) thread];
    int backoff = 1;

    while (! self.stopping.load (std::memory_order_relaxed))
    {
        const int task = pop (mainQueue, epoch);
        if (task >= 0)
        {
            runChain (task, epoch, thread, false, rng);
            backoff = 1;
            continue;
        }

        if (task == -2 || remaining.load (std::memory_order_acquire) <= 0)
            return;

        for (int i = 0; i < backoff; ++i)
            cpuPause();
        backoff = juce::jmin (backoff * 2, 64);
    }
}

void AudioWorkerPool::workerLoop (Worker& worker) noexcept
{
    // FTZ/DAZ is per-thread CPU state; the device callback's own guard does
    // not reach this thread.
    juce::ScopedNoDenormals noDenormals;

    auto registration = promoteWorkerThreadToRealtime ({});

    // Thread start only, never steady state. An unpromoted worker is the
    // classic source of dropouts with a low CPU meter: the audio thread
    // spins on a task whose worker Windows has scheduled out.
    if (registration.handle == nullptr)
        juce::Logger::writeToLog ("AudioWorkerPool: render worker " + juce::String (worker.index)
                                  + " has no MMCSS registration, it runs below the audio thread");

    auto joinedIndex = getAudioThreadTaskIndex();
    std::uint32_t rng = 0x6d2b79f5u * (std::uint32_t) (worker.index + 1);
    std::uint32_t seen = passEpoch.load (std::memory_order_acquire);
    auto idleSince = now();

    while (! worker.stopping.load (std::memory_order_relaxed))
    {
        const auto epoch = passEpoch.load (std::memory_order_acquire);
        if (epoch != seen)
        {
            seen = epoch;
            participate (epoch, worker.index, rng);
            idleSince = now();
            continue;
        }

        if (now() - idleSince < spinWindowTicks.load (std::memory_order_relaxed))
        {
            cpuPause();
            continue;
        }

        // About to sleep anyway: join the audio thread's MMCSS task if it
        // registered since (one syscall pair per device start).
        if (const auto index = getAudioThreadTaskIndex(); index != 0 && index != joinedIndex)
        {
            registration = promoteWorkerThreadToRealtime (registration);
            joinedIndex = index;
        }

        sleepers.fetch_add (1, std::memory_order_seq_cst);
        const auto word = wakeWord.load (std::memory_order_seq_cst);
        if (passEpoch.load (std::memory_order_seq_cst) == seen && ! worker.stopping.load (std::memory_order_relaxed))
            wakeWord.wait (word, std::memory_order_seq_cst);
        sleepers.fetch_sub (1, std::memory_order_seq_cst);
        idleSince = now();
    }

    revertWorkerThreadRealtime (registration);
}

void AudioWorkerPool::runPass (const PassJob& job) noexcept
{
    const auto& plan = *job.plan;
    const int numTasks = (int) plan.tasks.size();
    jassert (numTasks <= maxTasks);

    if (++callerEpoch == 0)
        ++callerEpoch;   // 0 is never a live epoch
    const auto epoch = callerEpoch;
    const auto base = (std::uint64_t) epoch << 32;

    currentJob.store (&job, std::memory_order_relaxed);
    for (int t = 0; t < numTasks; ++t)
        plan.pending[(size_t) t].store (plan.tasks[(size_t) t].initialPending, std::memory_order_relaxed);
    remaining.store (numTasks, std::memory_order_relaxed);

    for (auto* q : { &mainQueue, &audioQueue })
        q->write.store (base, std::memory_order_relaxed);
    for (auto* q : { &mainQueue, &audioQueue })
        q->read.store (base, std::memory_order_release);

    const bool shuffled = shuffle.load (std::memory_order_relaxed);
    const int numReady = (int) plan.initialReady.size();

    if (shuffled)
    {
        for (int i = 0; i < numReady; ++i)
            shuffleScratch[(size_t) i] = plan.initialReady[(size_t) i];
        for (int i = numReady; --i > 0;)
            std::swap (shuffleScratch[(size_t) i], shuffleScratch[(size_t) (nextRandom (callerRng) % (std::uint32_t) (i + 1))]);
    }

    for (int i = 0; i < numReady; ++i)
    {
        const int t = shuffled ? shuffleScratch[(size_t) i] : plan.initialReady[(size_t) i];
        push (plan.tasks[(size_t) t].audioThreadOnly ? audioQueue : mainQueue, t, epoch);
    }

    passEpoch.store (epoch, std::memory_order_seq_cst);
    wakeWord.fetch_add (1, std::memory_order_seq_cst);
    if (sleepers.load (std::memory_order_seq_cst) > 0)
        wakeWord.notify_all();

    // The caller works too, and owns the audio-thread-only queue.
    for (;;)
    {
        int task = pop (audioQueue, epoch);
        if (task < 0)
            task = pop (mainQueue, epoch);

        if (task >= 0)
        {
            runChain (task, epoch, 0, true, callerRng);
            continue;
        }

        // The pass barrier. acquire pairs with every finisher's acq_rel
        // decrement, so all task writes are visible past this point.
        if (remaining.load (std::memory_order_acquire) <= 0)
            break;

        cpuPause();
    }
}

} // namespace loom::render
