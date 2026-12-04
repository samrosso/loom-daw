#pragma once

#include <juce_core/juce_core.h>

namespace loom::sandbox
{

/**
    A named, auto-reset, cross-process event: how SandboxedPluginNode wakes
    its worker's pump thread the moment a frame is filled, instead of the
    worker discovering it on a 1 ms sleep poll.

    The poll made every sandboxed plugin cost the audio thread about a
    millisecond or more of spin per device callback, however cheap the plugin
    itself was (PerformanceTests' "sandboxed" baseline: ~1.6 ms per plugin
    per 512-sample callback). std::atomic::wait cannot be used here, since
    WaitOnAddress only works inside one process.

    Both processes open the same kernel object by a name derived from the
    shared region's file (wakeEventNameFor), so the control protocol needs
    no extra field.

    DESIGN NOTE: signal() is a non-blocking syscall (SetEvent) made from
    processBlock. It never waits on anything, the same class of call as the
    WakeByAddress AudioWorkerPool already makes on the audio thread to start
    a parallel pass. The caller skips it entirely while the worker is still
    spinning (RegionHeader::workerWaiting).
*/
class WakeEvent final
{
public:
    WakeEvent() = default;
    ~WakeEvent();

    // Creates the named event, or opens it if the other process already
    // did. Safe to call again; a valid event is kept. Not real-time safe.
    bool open (const juce::String& name);

    [[nodiscard]] bool isValid() const noexcept { return handle != nullptr; }

    // Wakes the one waiter, or makes its next wait() return at once.
    void signal() const noexcept;

    // Blocks until signalled or the timeout passes. Returns true if signalled.
    bool wait (int timeoutMs) const noexcept;

private:
    void* handle = nullptr;

    JUCE_DECLARE_NON_COPYABLE (WakeEvent)
};

juce::String wakeEventNameFor (const juce::File& regionFile);

} // namespace loom::sandbox
