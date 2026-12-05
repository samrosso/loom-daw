#pragma once

#include <juce_core/juce_core.h>

namespace loom::sandbox
{

/**
    Named auto-reset event that wakes the worker's pump thread.

    Replaces 1 ms polling, which cost the audio thread spin.
    std::atomic::wait only works within one process.
    Both processes derive the name from the region file.

    DESIGN NOTE: signal() is SetEvent, called from processBlock.
    It never waits. Skipped while the worker still spins.
*/
class WakeEvent final
{
public:
    WakeEvent() = default;
    ~WakeEvent();

    // Creates or opens. Safe to repeat. Not real-time safe.
    bool open (const juce::String& name);

    [[nodiscard]] bool isValid() const noexcept { return handle != nullptr; }

    // Wakes the waiter, or its next wait().
    void signal() const noexcept;

    // Blocks until signalled or the timeout passes. Returns true if signalled.
    bool wait (int timeoutMs) const noexcept;

private:
    void* handle = nullptr;

    JUCE_DECLARE_NON_COPYABLE (WakeEvent)
};

juce::String wakeEventNameFor (const juce::File& regionFile);

} // namespace loom::sandbox
