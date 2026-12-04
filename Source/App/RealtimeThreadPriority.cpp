#include "RealtimeThreadPriority.h"

#include <atomic>

#ifndef WIN32_LEAN_AND_MEAN
 #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>

namespace loom
{

namespace
{
    using SetCharacteristicsFn = HANDLE (WINAPI*) (LPCWSTR, LPDWORD);
    using SetPriorityFn        = BOOL (WINAPI*) (HANDLE, int);

    // Same value as AVRT_PRIORITY_HIGH in avrt.h, which may be absent.
    constexpr int avrtPriorityHigh = 1;

    using RevertFn             = BOOL (WINAPI*) (HANDLE);

    // DESIGN NOTE: resolved on first use by whichever thread asks first,
    // not only by prepareRealtimeThreadSupport(). The render workers start
    // before the first device callback, so a table filled in only at device
    // start left them reading null entry points: their MMCSS registration
    // failed silently and they ran at plain "highest" priority, below the
    // audio thread that spins waiting on them. A function-local static is
    // initialised once, thread safe, and costs one guard check afterwards.
    struct Avrt
    {
        Avrt() noexcept
        {
            if (auto* lib = LoadLibraryW (L"avrt.dll"))
            {
                setCharacteristics = reinterpret_cast<SetCharacteristicsFn> (
                    (void*) GetProcAddress (lib, "AvSetMmThreadCharacteristicsW"));
                setPriority = reinterpret_cast<SetPriorityFn> (
                    (void*) GetProcAddress (lib, "AvSetMmThreadPriority"));
                revertCharacteristics = reinterpret_cast<RevertFn> (
                    (void*) GetProcAddress (lib, "AvRevertMmThreadCharacteristics"));
            }
        }

        SetCharacteristicsFn setCharacteristics = nullptr;
        SetPriorityFn setPriority = nullptr;
        RevertFn revertCharacteristics = nullptr;
    };

    const Avrt& avrt() noexcept
    {
        static const Avrt instance;
        return instance;
    }

    std::atomic<unsigned long> audioTaskIndex { 0 };

    void optOutOfPowerThrottling() noexcept
    {
        THREAD_POWER_THROTTLING_STATE state {};
        state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
        state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
        state.StateMask = 0;
        SetThreadInformation (GetCurrentThread(), ThreadPowerThrottling, &state, sizeof (state));
    }
}

void prepareRealtimeThreadSupport() noexcept
{
    avrt();   // load here so the audio thread never pays for it

    PROCESS_POWER_THROTTLING_STATE state {};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    SetProcessInformation (GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof (state));
}

bool promoteCurrentThreadToRealtime() noexcept
{
    optOutOfPowerThrottling();

    auto* fn = avrt().setCharacteristics;
    if (fn == nullptr)
        return false;

    DWORD taskIndex = 0;
    // Handle is deliberately never released: the registration lives as long as the driver's thread.
    HANDLE handle = fn (L"Pro Audio", &taskIndex);
    if (handle == nullptr)
    {
        // JUCE's WASAPI thread and most ASIO drivers register their own
        // callback thread first. It is in MMCSS already, which is the goal.
        // Its task index is not readable, so workers keep a task of their own.
        return GetLastError() == ERROR_THREAD_ALREADY_IN_TASK;
    }

    if (auto* prio = avrt().setPriority)
        prio (handle, avrtPriorityHigh);

    audioTaskIndex.store (taskIndex, std::memory_order_relaxed);
    return true;
}

void revertWorkerThreadRealtime (WorkerRealtimeRegistration registration) noexcept
{
    if (registration.handle != nullptr)
        if (auto* revert = avrt().revertCharacteristics)
            revert ((HANDLE) registration.handle);
}

unsigned long getAudioThreadTaskIndex() noexcept
{
    return audioTaskIndex.load (std::memory_order_relaxed);
}

WorkerRealtimeRegistration promoteWorkerThreadToRealtime (WorkerRealtimeRegistration previous) noexcept
{
    if (previous.handle != nullptr)
        if (auto* revert = avrt().revertCharacteristics)
            revert ((HANDLE) previous.handle);

    optOutOfPowerThrottling();

    WorkerRealtimeRegistration result;
    auto* fn = avrt().setCharacteristics;
    if (fn == nullptr)
        return result;

    // A non-zero index joins that existing MMCSS task (the audio thread's).
    DWORD taskIndex = audioTaskIndex.load (std::memory_order_relaxed);
    HANDLE handle = fn (L"Pro Audio", &taskIndex);
    if (handle == nullptr && taskIndex != 0)
    {
        taskIndex = 0;   // the audio thread's task is gone; register a task of our own
        handle = fn (L"Pro Audio", &taskIndex);
    }
    if (handle == nullptr)
        return result;

    if (auto* prio = avrt().setPriority)
        prio (handle, avrtPriorityHigh);

    result.handle = handle;
    result.taskIndex = taskIndex;
    return result;
}

} // namespace loom
