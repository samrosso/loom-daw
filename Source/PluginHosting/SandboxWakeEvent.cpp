#include "SandboxWakeEvent.h"

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace loom::sandbox
{

juce::String wakeEventNameFor (const juce::File& regionFile)
{
    // "Local\" keeps the object inside this login session. The temp file's
    // own random name makes it unique per sandboxed node.
    return "Local\\LoomSandboxWake_" + regionFile.getFileNameWithoutExtension();
}

#if JUCE_WINDOWS

WakeEvent::~WakeEvent()
{
    if (handle != nullptr)
        CloseHandle (static_cast<HANDLE> (handle));
}

bool WakeEvent::open (const juce::String& name)
{
    if (handle == nullptr)
        handle = CreateEventW (nullptr, FALSE /* auto-reset */, FALSE, name.toWideCharPointer());

    return handle != nullptr;
}

void WakeEvent::signal() const noexcept
{
    if (handle != nullptr)
        SetEvent (static_cast<HANDLE> (handle));
}

bool WakeEvent::wait (int timeoutMs) const noexcept
{
    if (handle == nullptr)
        return false;

    return WaitForSingleObject (static_cast<HANDLE> (handle), (DWORD) juce::jmax (0, timeoutMs)) == WAIT_OBJECT_0;
}

#else

// Loom is Windows-only today. Without an event the worker keeps its old
// 1 ms poll (see PluginSandboxWorker's PumpThread).
WakeEvent::~WakeEvent() = default;
bool WakeEvent::open (const juce::String&) { return false; }
void WakeEvent::signal() const noexcept {}
bool WakeEvent::wait (int) const noexcept { return false; }

#endif

} // namespace loom::sandbox
