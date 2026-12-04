#pragma once

namespace loom
{

// Message thread, safe to call repeatedly. Resolves avrt.dll entry points once
// and opts the whole process out of Windows power throttling (EcoQoS).
void prepareRealtimeThreadSupport() noexcept;

// Call once, on the thread to promote, after prepareRealtimeThreadSupport().
// Registers it with MMCSS "Pro Audio" at high priority and opts it out of
// power throttling. Returns true if the thread is in MMCSS afterwards: either
// this call registered it, or the driver or JUCE already had.
bool promoteCurrentThreadToRealtime() noexcept;

// Parallel graph render: the MMCSS task index the audio thread last
// registered under (0 before any device started).
unsigned long getAudioThreadTaskIndex() noexcept;

// A render worker's MMCSS registration. Opaque handle; 0 means none.
struct WorkerRealtimeRegistration
{
    void* handle = nullptr;
    unsigned long taskIndex = 0;
};

// Call on a render worker thread. Drops `previous` (if any) and registers
// with MMCSS "Pro Audio" at high priority, joining the audio thread's task
// index when one is known so Windows schedules the group together.
WorkerRealtimeRegistration promoteWorkerThreadToRealtime (WorkerRealtimeRegistration previous) noexcept;

// Call on the same worker thread before it exits.
void revertWorkerThreadRealtime (WorkerRealtimeRegistration registration) noexcept;

} // namespace loom
