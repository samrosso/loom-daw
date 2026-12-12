#include "PluginSandboxWorker.h"
#include "../App/RealtimeThreadPriority.h"

#include <chrono>
#include <cstdlib>
#include <immintrin.h>
#include <thread>

namespace loom
{

// Runs filled slots through the plugin.
// The host audio thread spins until this thread notices.
// So how it idles is the whole sandbox cost.
//
// DESIGN NOTE: no sleep polling, which cost about 1 ms.
// Spin briefly after a block, for back-to-back offline frames.
// Then block on the WakeEvent, so idle pins no core.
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

        // Plugin audio path, so ask for real-time scheduling.
        prepareRealtimeThreadSupport();
        promoteCurrentThreadToRealtime();

        auto& header = *owner.region->header;
        const int numParams = owner.region->getNumParams();

        const auto isFilled = [&header] (std::memory_order order)
        {
            return static_cast<SlotState> (header.state.load (order)) == SlotState::filled;
        };

        // Only just after a block is another frame likely.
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
                    // Announce, then recheck. The host mirrors this order.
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
                // DESIGN NOTE: FTZ/DAZ is per thread, so guard here.
                const juce::ScopedNoDenormals noDenormals;

                // Push only parameters whose shared value moved.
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
                // Clamped, or a bad count overruns the region.
                const int numSamples = juce::jlimit (0, owner.region->getMaxBlockSize(),
                                                     header.numSamples.load (std::memory_order_relaxed));

                float* channelPtrs[maxChannels];
                for (int ch = 0; ch < numChannels; ++ch)
                    channelPtrs[ch] = owner.region->channel (ch);

                juce::AudioBuffer<float> buffer (channelPtrs, numChannels, numSamples);

                // MIDI out returns through the same buffer before `processed`.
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

    // Only bounds how long threadShouldExit() goes unchecked.
    static constexpr int idleWaitTimeoutMs = 50;

    PluginSandboxWorker& owner;
};

//==============================================================================
class PluginSandboxWorker::StateWatcher final : public juce::AudioProcessorListener,
                                                private juce::Timer
{
public:
    explicit StateWatcher (PluginSandboxWorker& ownerIn) : owner (ownerIn) { startTimer (100); }
    ~StateWatcher() override { stopTimer(); }

    void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}

    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
    {
        if (details.nonParameterStateChanged && ! restoring.load())
            pending.store (true);
    }

    // Message thread. A restore is not a user edit.
    void beginRestore() { restoring.store (true); }
    void endRestore()
    {
        pending.store (false);
        restoring.store (false);
    }

private:
    void timerCallback() override
    {
        if (pending.exchange (false))
            owner.sendMessageToCoordinator (sandbox::encodeSimpleMessage (sandbox::MessageType::stateChanged));
    }

    PluginSandboxWorker& owner;
    std::atomic<bool> pending { false };
    std::atomic<bool> restoring { false };
};

//==============================================================================
PluginSandboxWorker::PluginSandboxWorker() = default;

PluginSandboxWorker::~PluginSandboxWorker()
{
    if (pumpThread != nullptr)
        pumpThread->stopThread (2000);

    if (plugin != nullptr && stateWatcher != nullptr)
        plugin->removeListener (stateWatcher.get());
}

bool PluginSandboxWorker::connect (const juce::String& commandLine)
{
    return initialiseFromCommandLine (commandLine, sandbox::commandLineUniqueID);
}

void PluginSandboxWorker::handleConnectionLost()
{
    // One coordinator, one plugin: nothing left to do.
    // May run on a background thread. quit() allows that.
    juce::JUCEApplicationBase::quit();

    // DESIGN NOTE: quit() only posts a message.
    // A hung plugin blocks it, orphaning this process.
    // So force exit after a few seconds.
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

        // Deliberately not callAsync: crash immediately.
        case MessageType::simulateCrash:
            std::abort();
            break;

        case MessageType::simulateStateChange:
            juce::MessageManager::callAsync ([this]
            {
                const std::lock_guard<std::mutex> lock (pluginMutex);
                if (plugin != nullptr)
                    plugin->updateHostDisplay (juce::AudioProcessor::ChangeDetails{}.withNonParameterStateChanged (true));
            });
            break;

        default:
            jassertfalse;   // Never sent by this protocol. Programmer error.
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

        for (int i = 0; i < juce::jmin (plugin->getBusCount (true), sandbox::maxInputBuses); ++i)
            if (auto* bus = plugin->getBus (true, i))
                shape.inputBuses.push_back ({ bus->getName(),
                                              juce::jmin (sandbox::maxChannels,
                                                          bus->isEnabled() ? bus->getNumberOfChannels()
                                                                           : bus->getLastEnabledLayout().size()),
                                              bus->isEnabled() });

        // Output buses stay fixed: their enabled total.
        shape.numOutputChannels = juce::jmin (plugin->getTotalNumOutputChannels(), sandbox::maxChannels);
        shape.acceptsMidi = plugin->acceptsMidi();
        shape.producesMidi = plugin->producesMidi();
        shape.isInstrument = loaded.description.isInstrument;

        stateWatcher = std::make_unique<StateWatcher> (*this);
        plugin->addListener (stateWatcher.get());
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

    // May repeat. Stop the old pump before swapping regions.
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

    // Created by the host. Same name across re-attaches.
    if (! wakeEvent.open (sandbox::wakeEventNameFor (file)))
        juce::Logger::writeToLog ("PluginSandboxWorker: no wake event, falling back to a 1 ms poll");

    int latencySamples = 0, numInputChannels = 0;
    {
        const std::lock_guard<std::mutex> lock (pluginMutex);
        if (plugin != nullptr)
        {
            applyInputBusMask (req.enabledInputBuses);
            plugin->setPlayHead (&playHead);
            sampleRate = req.sampleRate;
            plugin->prepareToPlay (sampleRate, req.maxBlockSize);
            // Latency is only meaningful after prepareToPlay().
            latencySamples = plugin->getLatencySamples();
            numInputChannels = plugin->getTotalNumInputChannels();
        }
    }

    pumpThread = std::make_unique<PumpThread> (*this);
    pumpThread->startThread (juce::Thread::Priority::high);

    sendMessageToCoordinator (sandbox::encodeAttachAck (true, latencySamples, numInputChannels));
}

void PluginSandboxWorker::applyInputBusMask (uint32_t enabledInputBuses)
{
    bool released = false;
    for (int i = 0; i < juce::jmin (plugin->getBusCount (true), sandbox::maxInputBuses); ++i)
    {
        auto* bus = plugin->getBus (true, i);
        const bool wanted = ((enabledInputBuses >> i) & 1u) != 0;
        if (bus == nullptr || bus->isEnabled() == wanted)
            continue;

        if (! released)
        {
            plugin->releaseResources();
            released = true;
        }
        if (! bus->enable (wanted))
            juce::Logger::writeToLog ("PluginSandboxWorker: plugin refused to toggle input bus " + juce::String (i));
    }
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
            if (stateWatcher != nullptr)
                stateWatcher->beginRestore();
            plugin->setStateInformation (state.getData(), (int) state.getSize());
            if (stateWatcher != nullptr)
                stateWatcher->endRestore();
            success = true;

            const auto& liveParams = plugin->getParameters();
            currentValues.reserve ((size_t) liveParams.size());

            for (int i = 0; i < liveParams.size(); ++i)
            {
                const float v = liveParams.getUnchecked (i)->getValue();
                currentValues.push_back (v);

                // Mark as applied and update the region, same lock.
                // Else the pump replays the old value over the state.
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
