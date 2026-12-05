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
    Real-time workers helping the audio thread run a task graph.

    Steady state never allocates, locks or makes syscalls.
    Workers block only after a short idle spin.

    DESIGN NOTE: cursors and slots carry the pass epoch.
    Workers read the plan only after claiming a task.
    So it is alive. Late workers just fail claims.

    DESIGN NOTE: dependency counters decrement with acq_rel.
    The zeroing thread runs or queues the successor.
    This makes FeedbackDelay and MidiSwitch hand-offs safe.
    The pass barrier orders consecutive passes.
*/
class AudioWorkerPool
{
public:
    static constexpr int maxThreads = 64;        // calling thread included
    static constexpr int maxTasks = 32768;

    struct PassJob
    {
        const RenderPlan* plan = nullptr;

        // `thread` is 0 for the caller. Returns render ticks.
        std::int64_t (*run) (void* context, int task, int thread) noexcept = nullptr;
        void* context = nullptr;
    };

    AudioWorkerPool();
    ~AudioWorkerPool();

    // Message thread. Workers besides the caller, clamped.
    // Safe during passes: stopping workers finish their task.
    void setNumWorkers (int numWorkers);
    [[nodiscard]] int getNumWorkers() const noexcept { return activeWorkers.load (std::memory_order_relaxed); }

    // Idle spin time before sleeping.
    void setSpinWindowMicroseconds (double us) noexcept;

    // Audio thread. Returns when all tasks ran. Resets counters.
    void runPass (const PassJob& job) noexcept;

    // Test-only random scheduling and delays. Output must match.
    void setShuffle (bool enabled, double maxDelayUs = 50.0) noexcept;

    // Monotonic busy ticks. 0 is the caller.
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
