#pragma once

#include "PluginHost.h"
#include "PluginSandboxProtocol.h"
#include "SandboxWakeEvent.h"

#include <juce_events/juce_events.h>

#include <mutex>

namespace loom
{

/**
    Worker half of the plugin sandbox.
    Hosts one plugin in a disposable Loom.exe re-exec.

    DESIGN NOTE: no pre-scan before loading.
    This process already is the isolation boundary.
*/
class PluginSandboxWorker final : private juce::ChildProcessWorker
{
public:
    PluginSandboxWorker();
    ~PluginSandboxWorker() override;

    // Connects if commandLine carries the sandbox prefix.
    bool connect (const juce::String& commandLine);

private:
    void handleMessageFromCoordinator (const juce::MemoryBlock&) override;
    void handleConnectionLost() override;

    // All run on the message thread.
    // Some formats need it, notably VST3 COM apartments.
    void handleLoadPlugin (const sandbox::LoadPluginRequest&);
    void handleAttachSharedMemory (const sandbox::AttachSharedMemoryRequest&);
    void handleGetState();
    void handleSetState (const juce::MemoryBlock& state);

    // Caller holds pluginMutex, with the pump stopped.
    void applyInputBusMask (uint32_t enabledInputBuses);

    class PumpThread;
    friend class PumpThread;

    // Coalesces the plugin's non-parameter state changes.
    // Its callback runs on any thread. It only sets a flag.
    class StateWatcher;
    std::unique_ptr<StateWatcher> stateWatcher;

    PluginHost pluginHost;

    // Guards `plugin` between the message thread and PumpThread.
    // Worker process only. The host audio thread never takes it.
    std::mutex pluginMutex;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::vector<float> lastAppliedParamValue;   // PumpThread-only after the first attach

    std::unique_ptr<juce::MemoryMappedFile> mapping;
    std::unique_ptr<sandbox::RegionView> region;

    // Read only inside processBlock on PumpThread.
    struct RegionPlayHead final : juce::AudioPlayHead
    {
        sandbox::RegionView* region = nullptr;

        juce::Optional<PositionInfo> getPosition() const override
        {
            return region != nullptr ? sandbox::unpackTransport (region->header->transport)
                                     : juce::Optional<PositionInfo> {};
        }
    };

    RegionPlayHead playHead;
    juce::MidiBuffer pumpMidi;   // PumpThread-only, preallocated at attach

    // PumpThread idles on this. Declared first so it outlives it.
    sandbox::WakeEvent wakeEvent;
    std::unique_ptr<PumpThread> pumpThread;

    double sampleRate = 44100.0;
    int blockSize = 512;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginSandboxWorker)
};

// Owns the worker for the process lifetime.
// Does not quit(). handleConnectionLost() does that.
void runPluginSandboxWorker (const juce::String& commandLine, std::unique_ptr<PluginSandboxWorker>& ownerSlot);

} // namespace loom
