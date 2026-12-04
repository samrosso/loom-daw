#include "PluginSandboxWorker.h"
#include "../App/RealtimeThreadPriority.h"

#include <chrono>
#include <cstdlib>
#include <immintrin.h>
#include <thread>

namespace loom
{

// M9, §5.3: the audio-thread-equivalent inside the worker process - watches
// the shared region for a block the coordinator has filled, runs it through
// the real plugin, and hands the result back. This thread has no real-time
// contract of its own (§2.3's rule targets the *coordinator* process's
// SandboxedPluginNode::processBlock, which never blocks on anything this
// thread touches - see PluginSandboxWorker.h's class comment), but the
// coordinator's audio thread spins for as long as this thread takes to
// notice a filled slot, so how it idles is the whole cost of a sandboxed
// plugin.
//
// DESIGN NOTE: this used to be a `wait (1)` sleep poll. That put about a
// millisecond or more of audio-thread spin on every sandboxed plugin, every
// device callback (PerformanceTests' "sandboxed" baseline measured ~1.6 ms
// per plugin). It now spins briefly right after a block, which catches
// back-to-back frames (offline export) at no wake cost, then blocks on the
// coordinator's cross-process WakeEvent, so an idle plugin still pins no
// core. See SandboxWakeEvent.h and RegionHeader::workerWaiting.
class PluginSandboxWorker::PumpThread final : public juce::Thread
{
public:
    explicit PumpThread (PluginSandboxWorker& ownerIn)
        : juce::Thread ("Loom Sandbox Pump"), owner (ownerIn)
    {
    }

    void run() override
    {
        using namespace sandbox;

        // This thread sits on the plugin audio path; ask Windows to schedule it as real-time.
        prepareRealtimeThreadSupport();
        promoteCurrentThreadToRealtime();

        auto& header = *owner.region->header;
        const int numParams = owner.region->getNumParams();

        const auto isFilled = [&header] (std::memory_order order)
        {
            return static_cast<SlotState> (header.state.load (order)) == SlotState::filled;
        };

        // True right after a processed block: only then is another frame
        // likely to follow within the spin window.
        bool hot = false;

        while (! threadShouldExit())
        {
            if (! isFilled (std::memory_order_acquire))
            {
                if (hot)
                {
                    hot = false;
                    const auto spinEnd = juce::Time::getHighResolutionTicks()
                                       + juce::Time::secondsToHighResolutionTicks (spinWindowSeconds);
                    bool found = false;
                    while (! found && juce::Time::getHighResolutionTicks() < spinEnd)
                    {
                        for (int i = 0; i < 32; ++i)
                            _mm_pause();
                        found = isFilled (std::memory_order_acquire);
                    }
                    if (! found)
                        continue;   // falls into the blocking wait below
                }
                else if (! owner.wakeEvent.isValid())
                {
                    wait (1);       // no event on this platform: the old poll
                    continue;
                }
                else
                {
                    // Announce the wait, then recheck: the coordinator
                    // stores `filled` first and reads this flag second, so
                    // one of us always sees the other.
                    header.workerWaiting.store (1, std::memory_order_seq_cst);
                    if (! isFilled (std::memory_order_seq_cst))
                        owner.wakeEvent.wait (idleWaitTimeoutMs);
                    header.workerWaiting.store (0, std::memory_order_seq_cst);
                    continue;
                }
            }

            hot = true;

            const std::lock_guard<std::mutex> lock (owner.pluginMutex);

            if (owner.plugin != nullptr)
            {
                // DESIGN NOTE: FTZ/DAZ is per-thread state, so this pump thread
                // needs its own guard rather than relying on LoomAudioEngine's.
                const juce::ScopedNoDenormals noDenormals;

                // Host -> plugin: only push a parameter whose shared value
                // actually moved since the last block - same "poll, diff,
                // push only what changed" contract ClapPluginInstance::
                // processBlock already established for M7's audio-thread
                // param push (see its comment), applied here one process
                // boundary further out.
                const auto& liveParams = owner.plugin->getParameters();
                for (int i = 0; i < numParams && i < liveParams.size(); ++i)
                {
                    const float v = owner.region->param (i).load (std::memory_order_relaxed);
                    if (! juce::approximatelyEqual (v, owner.lastAppliedParamValue[(size_t) i]))
                    {
                        liveParams.getUnchecked (i)->setValueNotifyingHost (v);
                        owner.lastAppliedParamValue[(size_t) i] = v;
                    }
                }

                const int numChannels = juce::jlimit (0, owner.region->getNumChannels(),
                                                      header.numChannels.load (std::memory_order_relaxed));
                // Clamped like numChannels: the region holds at most
                // maxBlockSize samples per channel, and a bad count would
                // have the plugin read and write past it.
                const int numSamples = juce::jlimit (0, owner.region->getMaxBlockSize(),
                                                     header.numSamples.load (std::memory_order_relaxed));

                float* channelPtrs[maxChannels];
                for (int ch = 0; ch < numChannels; ++ch)
                    channelPtrs[ch] = owner.region->channel (ch);

                juce::AudioBuffer<float> buffer (channelPtrs, numChannels, numSamples);

                // MIDI in, then the plugin's MIDI out written back through
                // the same buffer, before `processed` hands the slot back.
                auto& midi = owner.pumpMidi;
                midi.clear();
                readMidiArea (owner.region->midiIn(), header.midiInBytes.load (std::memory_order_relaxed), midi);

                owner.plugin->processBlock (buffer, midi);

                header.midiOutBytes.store (owner.plugin->producesMidi() ? writeMidiArea (owner.region->midiOut(), midi) : 0,
                                           std::memory_order_relaxed);
            }
            else
            {
                header.midiOutBytes.store (0, std::memory_order_relaxed);
            }

            header.state.store (static_cast<uint32_t> (SlotState::processed), std::memory_order_release);
        }
    }

private:
    // Matches AudioWorkerPool's own default spin window.
    static constexpr double spinWindowSeconds = 200.0e-6;

    // Only bounds how long threadShouldExit() goes unchecked while idle.
    static constexpr int idleWaitTimeoutMs = 50;

    PluginSandboxWorker& owner;
};

//==============================================================================
PluginSandboxWorker::PluginSandboxWorker() = default;

PluginSandboxWorker::~PluginSandboxWorker()
{
    if (pumpThread != nullptr)
        pumpThread->stopThread (2000);
}

bool PluginSandboxWorker::connect (const juce::String& commandLine)
{
    return initialiseFromCommandLine (commandLine, sandbox::commandLineUniqueID);
}

void PluginSandboxWorker::handleConnectionLost()
{
    // juce::ChildProcessWorker::handleConnectionLost's own doc comment:
    // "if your process only exists to act as a worker, you should probably
    // exit when this happens" - this process hosts exactly one plugin for
    // exactly one coordinator; once that coordinator is gone (a normal
    // shutdown, or SandboxedPluginNode::simulateCrash() having just killed
    // this very process a moment ago), there's nothing left for it to do.
    // May be called from a background thread (same doc comment) - quit() is
    // documented safe to call from any thread.
    juce::JUCEApplicationBase::quit();

    // DESIGN NOTE: quit() only posts a message. A worker whose message
    // thread is stuck in a hung plugin never runs it, and the coordinator
    // never terminates the child itself, so it outlived Loom. This runs on
    // the connection thread, not the message thread: give a clean quit a
    // few seconds, then end the process regardless.
    std::thread ([]
    {
        std::this_thread::sleep_for (std::chrono::seconds (3));
        juce::Process::terminate();
    }).detach();
}

void PluginSandboxWorker::handleMessageFromCoordinator (const juce::MemoryBlock& mb)
{
    using namespace sandbox;

    switch (peekMessageType (mb))
    {
        case MessageType::loadPlugin:
        {
            auto req = decodeLoadPlugin (mb);
            juce::MessageManager::callAsync ([this, req] { handleLoadPlugin (req); });
            break;
        }

        case MessageType::attachSharedMemory:
        {
            auto req = decodeAttachSharedMemory (mb);
            juce::MessageManager::callAsync ([this, req] { handleAttachSharedMemory (req); });
            break;
        }

        case MessageType::getState:
            juce::MessageManager::callAsync ([this] { handleGetState(); });
            break;

        case MessageType::setState:
        {
            auto state = decodeSetState (mb);
            juce::MessageManager::callAsync ([this, state] { handleSetState (state); });
            break;
        }

        // §8 M9's acceptance criterion needs an unambiguous, immediate
        // crash - deliberately not dispatched via callAsync (no reason to
        // wait for the message thread to be free), matching
        // LoomCrashTestPluginProcessor's std::abort() precedent from M6 (see
        // its class comment: "guaranteed, portable, unambiguous abnormal
        // termination, not undefined behaviour a future compiler could
        // optimise away").
        case MessageType::simulateCrash:
            std::abort();
            break;

        default:
            jassertfalse;   // a message type this project's own protocol never sends - programmer error
            break;
    }
}

void PluginSandboxWorker::handleLoadPlugin (const sandbox::LoadPluginRequest& req)
{
    sampleRate = req.sampleRate;
    blockSize = req.blockSize;

    auto loaded = pluginHost.loadPlugin (req.path, req.formatName, req.sampleRate, req.blockSize);

    if (loaded.instance == nullptr)
    {
        sendMessageToCoordinator (sandbox::encodeLoadResult (false, loaded.error, {}, {}, {}));
        return;
    }

    std::vector<sandbox::ParamInfo> params;
    sandbox::PluginShape shape;

    {
        const std::lock_guard<std::mutex> lock (pluginMutex);
        plugin = std::move (loaded.instance);

        const auto& liveParams = plugin->getParameters();
        for (auto* p : liveParams)
            params.push_back ({ p->getName (256), p->getDefaultValue() });

        lastAppliedParamValue.assign (params.size(), 0.0f);
        for (int i = 0; i < liveParams.size(); ++i)
            lastAppliedParamValue[(size_t) i] = liveParams.getUnchecked (i)->getValue();

        // Totals, not just bus 0: PluginHost leaves secondary buses at the
        // plugin's own default, and the sandbox has no bus toggles (status.md
        // known gap), so whatever is enabled now is the layout.
        shape.numInputChannels = juce::jmin (plugin->getTotalNumInputChannels(), sandbox::maxChannels);
        shape.numOutputChannels = juce::jmin (plugin->getTotalNumOutputChannels(), sandbox::maxChannels);
        shape.acceptsMidi = plugin->acceptsMidi();
        shape.producesMidi = plugin->producesMidi();
        shape.isInstrument = loaded.description.isInstrument;
    }

    sendMessageToCoordinator (sandbox::encodeLoadResult (true, {}, loaded.description.name,
                                                         loaded.description.manufacturerName, params, shape));
}

void PluginSandboxWorker::handleAttachSharedMemory (const sandbox::AttachSharedMemoryRequest& req)
{
    const juce::File file (req.filePath);
    auto newMapping = std::make_unique<juce::MemoryMappedFile> (file, juce::MemoryMappedFile::readWrite);

    if (newMapping->getData() == nullptr)
    {
        juce::Logger::writeToLog ("PluginSandboxWorker: failed to map shared memory file " + req.filePath);
        sendMessageToCoordinator (sandbox::encodeAttachAck (false));
        return;
    }

    // prepareToPlay() can legitimately be called more than once on the
    // coordinator side (a device buffer-size change) - stop the previous
    // pump before swapping mapping/region out from under it.
    if (pumpThread != nullptr)
    {
        pumpThread->stopThread (2000);
        pumpThread.reset();
    }

    mapping = std::move (newMapping);
    const int numChannels = juce::jlimit (0, sandbox::maxChannels, req.numChannels);

    if (mapping->getSize() < sandbox::regionSizeFor (req.numParams, req.maxBlockSize, numChannels))
    {
        juce::Logger::writeToLog ("PluginSandboxWorker: shared memory file is smaller than requested " + req.filePath);
        playHead.region = nullptr;
        region.reset();
        mapping.reset();
        sendMessageToCoordinator (sandbox::encodeAttachAck (false));
        return;
    }

    region = std::make_unique<sandbox::RegionView> (mapping->getData(), req.numParams, req.maxBlockSize, numChannels);
    playHead.region = region.get();
    pumpMidi.ensureSize (sandbox::midiAreaBytes * 2);

    // The coordinator created this before sending the attach request; the
    // region file, and so the name, is the same across re-attaches.
    if (! wakeEvent.open (sandbox::wakeEventNameFor (file)))
        juce::Logger::writeToLog ("PluginSandboxWorker: no wake event, falling back to a 1 ms poll");

    int latencySamples = 0;
    {
        const std::lock_guard<std::mutex> lock (pluginMutex);
        if (plugin != nullptr)
        {
            plugin->setPlayHead (&playHead);
            plugin->prepareToPlay (sampleRate, req.maxBlockSize);
            // latency-compensation pass: read right after prepareToPlay(),
            // the earliest point this is meaningful for either hosted format
            // - see encodeAttachAck's own comment for why this message, not
            // loadResult, is what carries it.
            latencySamples = plugin->getLatencySamples();
        }
    }

    pumpThread = std::make_unique<PumpThread> (*this);
    pumpThread->startThread (juce::Thread::Priority::high);

    sendMessageToCoordinator (sandbox::encodeAttachAck (true, latencySamples));
}

void PluginSandboxWorker::handleGetState()
{
    juce::MemoryBlock state;

    {
        const std::lock_guard<std::mutex> lock (pluginMutex);
        if (plugin != nullptr)
            plugin->getStateInformation (state);
    }

    sendMessageToCoordinator (sandbox::encodeStateResult (state));
}

void PluginSandboxWorker::handleSetState (const juce::MemoryBlock& state)
{
    std::vector<float> currentValues;
    bool success = false;

    {
        const std::lock_guard<std::mutex> lock (pluginMutex);

        if (plugin != nullptr)
        {
            plugin->setStateInformation (state.getData(), (int) state.getSize());
            success = true;

            const auto& liveParams = plugin->getParameters();
            currentValues.reserve ((size_t) liveParams.size());

            for (int i = 0; i < liveParams.size(); ++i)
            {
                const float v = liveParams.getUnchecked (i)->getValue();
                currentValues.push_back (v);

                // Record the resynced value as "already applied" so
                // PumpThread doesn't mistake our own resync for a fresh
                // host-initiated change on the next block. The region gets
                // the value too, under the same lock the pump takes: the
                // pump diffs region against applied, so a region still
                // holding the old value read as a host edit and pushed it
                // back over the state just loaded.
                if ((size_t) i < lastAppliedParamValue.size())
                    lastAppliedParamValue[(size_t) i] = v;
                if (region != nullptr && i < region->getNumParams())
                    region->param (i).store (v, std::memory_order_relaxed);
            }
        }
    }

    sendMessageToCoordinator (sandbox::encodeSetStateAck (success, currentValues));
}

void runPluginSandboxWorker (const juce::String& commandLine, std::unique_ptr<PluginSandboxWorker>& ownerSlot)
{
    auto worker = std::make_unique<PluginSandboxWorker>();

    if (! worker->connect (commandLine))
    {
        juce::Logger::writeToLog ("runPluginSandboxWorker: failed to connect to coordinator - exiting");
        juce::JUCEApplicationBase::getInstance()->setApplicationReturnValue (1);
        juce::JUCEApplicationBase::quit();
        return;
    }

    ownerSlot = std::move (worker);
}

} // namespace loom
