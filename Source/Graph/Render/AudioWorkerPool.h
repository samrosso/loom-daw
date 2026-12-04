#pragma once

#include "RenderPlan.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace loom::render
{

/**
    Real-time worker threads that help the calling (audio) thread run one
    pass's task graph (the removed spec 2026-11-09-parallel-audio-graph-design (git history),
    "Worker pool").

    Steady state never allocates, locks or makes a syscall: tasks move
    through two fixed arrays of epoch-tagged slots, dependency counters are
    the plan's own atomics, and a worker only blocks (std::atomic::wait,
    WaitOnAddress underneath) after a short spin window with no pass to run.

    DESIGN NOTE, why nothing stale is ever touched: every queue cursor and
    slot carries the pass epoch in its high 32 bits. A worker reads the
    pass description (the plan) only after it has claimed a task of the
    current epoch, and the pass cannot end while that task is unfinished, so
    the plan it reads is always alive. A worker that wakes late finds every
    claim failing on the epoch and simply waits for the next pass.

    DESIGN NOTE, happens-before: a finishing task decrements each
    successor's pending count with acq_rel, and the thread that drops it to
    zero is the one that runs or queues it. That chain is what makes the
    FeedbackDelay and MidiSwitch shared-state hand-offs safe across threads.
    The pass barrier (the caller waiting for `remaining` to reach zero with
    acquire) orders consecutive passes, so a node running on a different
    thread each pass still sees its own previous state.
*/
class AudioWorkerPool
{
public:
    static constexpr int maxThreads = 64;        // calling thread included
    static constexpr int maxTasks = 32768;

    struct PassJob
    {
        const RenderPlan* plan = nullptr;

        // Runs one task; `thread` is 0 for the caller, 1.. for workers.
        // Returns the task's render time in high-resolution ticks.
        std::int64_t (*run) (void* context, int task, int thread) noexcept = nullptr;
        void* context = nullptr;
    };

    AudioWorkerPool();
    ~AudioWorkerPool();

    // Message thread. Threads besides the caller; clamped to
    // [0, maxThreads - 1]. Safe while passes run: a stopping worker finishes
    // the task it holds first, and a new one joins at its next claim.
    void setNumWorkers (int numWorkers);
    [[nodiscard]] int getNumWorkers() const noexcept { return activeWorkers.load (std::memory_order_relaxed); }

    // How long an idle worker keeps spinning after a pass before it sleeps.
    void setSpinWindowMicroseconds (double us) noexcept;

    // Calling thread (the audio thread). Returns once every task has run.
    // The plan's pending counters are reset here.
    void runPass (const PassJob& job) noexcept;

    // Test-only scheduling shuffle: randomised queue order, no direct
    // successor hand-off, and a random spin of up to maxDelayUs before each
    // task. Output must not change.
    void setShuffle (bool enabled, double maxDelayUs = 50.0) noexcept;

    // Per-thread busy time in high-resolution ticks, monotonic. 0 = caller.
    [[nodiscard]] std::int64_t getBusyTicks (int thread) const noexcept
    {
        return thread >= 0 && thread < maxThreads ? busy[(size_t) thread].ticks.load (std::memory_order_relaxed) : 0;
    }

private:
    class Worker;

    struct alignas (64) Queue
    {
        std::atomic<std::uint64_t> write { 0 };
        alignas (64) std::atomic<std::uint64_t> read { 0 };
        std::unique_ptr<std::atomic<std::uint64_t>[]> slots;
    };

    struct alignas (64) BusyCounter
    {
        std::atomic<std::int64_t> ticks { 0 };
    };

    void push (Queue& q, int task, std::uint32_t epoch) noexcept;
    int pop (Queue& q, std::uint32_t epoch) noexcept;   // task, -1 empty for now, -2 epoch over
    void runChain (int task, std::uint32_t epoch, int thread, bool isCaller, std::uint32_t& rng) noexcept;
    void workerLoop (Worker& worker) noexcept;
    void participate (std::uint32_t epoch, int thread, std::uint32_t& rng) noexcept;
    void wakeAll() noexcept;

    Queue mainQueue, audioQueue;

    alignas (64) std::atomic<std::uint32_t> passEpoch { 0 };
    std::atomic<const PassJob*> currentJob { nullptr };
    alignas (64) std::atomic<int> remaining { 0 };
    alignas (64) std::atomic<std::uint32_t> wakeWord { 0 };
    std::atomic<int> sleepers { 0 };

    std::array<BusyCounter, maxThreads> busy;

    std::atomic<bool> shuffle { false };
    std::atomic<std::int64_t> shuffleMaxDelayTicks { 0 };
    std::atomic<std::int64_t> spinWindowTicks { 0 };
    std::unique_ptr<int[]> shuffleScratch;   // caller only

    std::uint32_t callerEpoch = 0;          // caller only
    std::uint32_t callerRng = 0x9e3779b9u;  // caller only

    std::array<std::unique_ptr<Worker>, maxThreads> workers;   // [1, numWorkers]
    int numWorkers = 0;                                        // message thread
    std::atomic<int> activeWorkers { 0 };                      // numWorkers, for the audio thread

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioWorkerPool)
};

} // namespace loom::render
