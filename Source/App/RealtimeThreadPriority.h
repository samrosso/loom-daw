#pragma once

namespace loom
{

// Message thread, repeatable. Loads avrt.dll and
// opts the process out of EcoQoS.
void prepareRealtimeThreadSupport() noexcept;

// Call on the thread, after prepareRealtimeThreadSupport().
// MMCSS "Pro Audio", no power throttling.
// True if the thread is in MMCSS afterwards.
bool promoteCurrentThreadToRealtime() noexcept;

// The audio thread's MMCSS task index, 0 before start.
unsigned long getAudioThreadTaskIndex() noexcept;

// A render worker's MMCSS registration. Opaque handle; 0 means none.
struct WorkerRealtimeRegistration
{
    void* handle = nullptr;
    unsigned long taskIndex = 0;
};

// Call on a render worker. Drops `previous`, registers
// in the audio thread's task if known.
WorkerRealtimeRegistration promoteWorkerThreadToRealtime (WorkerRealtimeRegistration previous) noexcept;

// Call on the same worker thread before it exits.
void revertWorkerThreadRealtime (WorkerRealtimeRegistration registration) noexcept;

} // namespace loom
