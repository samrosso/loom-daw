#pragma once

#include "PluginHost.h"
#include "PluginSandboxProtocol.h"
#include "SandboxWakeEvent.h"

#include <juce_events/juce_events.h>

#include <mutex>

namespace loom
{

/**
    M9, §5.3/§8: the worker half of the out-of-process plugin sandbox. Runs in
    its own disposable process (this same Loom.exe, re-exec'd with
    `--loomPluginSandbox:<pipe>` — see Main.cpp's runPluginSandboxWorker and
    SandboxedPluginNode.cpp, the coordinator half), hosts exactly one plugin
    via the same PluginHost every in-process load already uses, and answers
    the control-channel protocol PluginSandboxProtocol.h defines.

    DESIGN NOTE: unlike M6's PluginScanner (which pre-scans a plugin in an
    isolated process *before* ever loading it in the main process — see its
    class comment), this doesn't pre-scan before loading here. The worker
    process itself already *is* the isolation boundary: if the plugin crashes
    during PluginHost::loadPlugin() below, this whole disposable process dies,
    ChildProcessCoordinator::handleConnectionLost() fires on the coordinator
    side before any LoadResult ever arrives, and SandboxedPluginNode::create()
    reports that the same way it reports any other load failure. Scanning
    first here would just be redundant isolation for a crash that's already
    contained.

    Owns the loaded plugin and the memory-mapped audio region jointly with a
    dedicated PumpThread (defined in the .cpp) — see pluginMutex's comment for
    why both need to touch the same juce::AudioPluginInstance safely.
*/
class PluginSandboxWorker final : private juce::ChildProcessWorker
{
public:
    PluginSandboxWorker();
    ~PluginSandboxWorker() override;

    // Checks commandLine for this project's "--loomPluginSandbox:<pipe>"
    // prefix and connects if present — mirrors juce::ChildProcessWorker::
    // initialiseFromCommandLine's own contract exactly (see LoomApplication::
    // moreThanOneInstanceAllowed/initialise in Main.cpp, the caller).
    bool connect (const juce::String& commandLine);

private:
    void handleMessageFromCoordinator (const juce::MemoryBlock&) override;
    void handleConnectionLost() override;

    // All four run on the message thread (dispatched via
    // juce::MessageManager::callAsync from handleMessageFromCoordinator,
    // which JUCE's own docs warn may be called from a background thread) —
    // plugin construction/state calls have message-thread affinity
    // requirements for at least some real formats (VST3's COM apartment
    // threading being the sharpest example), the same reasoning
    // PluginScanner/runScanPlugin already rely on by virtue of running
    // entirely inside JUCEApplication::initialise().
    void handleLoadPlugin (const sandbox::LoadPluginRequest&);
    void handleAttachSharedMemory (const sandbox::AttachSharedMemoryRequest&);
    void handleGetState();
    void handleSetState (const juce::MemoryBlock& state);

    class PumpThread;
    friend class PumpThread;

    PluginHost pluginHost;

    // Guards `plugin` against concurrent access from the message thread
    // (handleLoadPlugin/handleAttachSharedMemory/handleGetState/
    // handleSetState above) and PumpThread's processBlock loop. Not on the
    // real-time-constrained side of this project's §2.3 rule — that rule
    // targets SandboxedPluginNode::processBlock, in the *coordinator*
    // process, which never blocks on this mutex; it only spins on shared-
    // memory atomics (see PluginSandboxProtocol.h's class comment). This
    // mutex lives entirely in the disposable worker process, on threads with
    // no real-time contract.
    std::mutex pluginMutex;
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::vector<float> lastAppliedParamValue;   // PumpThread-only after the first attach

    std::unique_ptr<juce::MemoryMappedFile> mapping;
    std::unique_ptr<sandbox::RegionView> region;

    // The coordinator's play head for the current frame, read out of the
    // shared region. Set on the plugin at attach; only read inside its
    // processBlock on PumpThread, after the slot handshake.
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

    // What PumpThread blocks on while idle; the coordinator signals it when
    // it fills the slot. Declared before pumpThread so it outlives it.
    sandbox::WakeEvent wakeEvent;
    std::unique_ptr<PumpThread> pumpThread;

    double sampleRate = 44100.0;
    int blockSize = 512;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginSandboxWorker)
};

// Entry point called from LoomApplication::initialise() when the command
// line carries the sandbox worker prefix — see Main.cpp. Owns the
// PluginSandboxWorker for the process's lifetime; unlike --scan-plugin's
// runScanPlugin(), this deliberately does not call quit() itself, since a
// worker has to keep servicing the control/audio channels until the
// coordinator disconnects (PluginSandboxWorker::handleConnectionLost() is
// what calls quit(), matching juce::ChildProcessWorker's own doc comment:
// "if your process only exists to act as a worker, you should probably exit
// when this happens").
void runPluginSandboxWorker (const juce::String& commandLine, std::unique_ptr<PluginSandboxWorker>& ownerSlot);

} // namespace loom
