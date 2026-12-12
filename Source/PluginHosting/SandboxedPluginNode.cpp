#include "SandboxedPluginNode.h"

#include <cstring>
#include <deque>
#include <immintrin.h>

namespace loom
{

//==============================================================================
// Turns background-thread IPC callbacks into a blocking request().
// Blocks the message thread, never the audio thread.
class SandboxedPluginNode::Coordinator final : public juce::ChildProcessCoordinator
{
public:
    Coordinator() = default;

    // Set from handleConnectionLost(), read by the node on any thread.
    std::atomic<bool> crashedFlag { false };

    void handleMessageFromWorker (const juce::MemoryBlock& mb) override
    {
        if (sandbox::peekMessageType (mb) == sandbox::MessageType::stateChanged)
        {
            const std::lock_guard<std::mutex> lock (notifierMutex);
            if (stateChangeNotifier != nullptr)
                stateChangeNotifier->triggerAsyncUpdate();
            return;
        }

        {
            const std::lock_guard<std::mutex> lock (responseMutex);
            responses.push_back (mb);
        }
        responseEvent.signal();
    }

    // Likely a background thread. This is the crash signal.
    void handleConnectionLost() override
    {
        crashedFlag.store (true, std::memory_order_release);

        // Fails an in-flight request() promptly.
        responseEvent.signal();
    }

    // Blocks up to timeoutMs for a reply of type `expected`.
    // Returns an empty block on timeout, send failure or crash.
    //
    // DESIGN NOTE: timed-out requests still get late replies.
    // Replies are queued, and leftovers dropped before sending.
    // Otherwise one late reply poisons every later request.
    juce::MemoryBlock request (const juce::MemoryBlock& message, sandbox::MessageType expected, int timeoutMs)
    {
        {
            const std::lock_guard<std::mutex> lock (responseMutex);
            responses.clear();
        }
        responseEvent.reset();

        if (crashedFlag.load (std::memory_order_acquire) || ! sendMessageToWorker (message))
            return {};

        const auto deadline = juce::Time::getMillisecondCounterHiRes() + (double) timeoutMs;

        for (;;)
        {
            {
                const std::lock_guard<std::mutex> lock (responseMutex);
                while (! responses.empty())
                {
                    auto mb = std::move (responses.front());
                    responses.pop_front();
                    if (sandbox::peekMessageType (mb) == expected)
                        return mb;
                }
            }

            if (crashedFlag.load (std::memory_order_acquire))
                return {};

            const auto remaining = deadline - juce::Time::getMillisecondCounterHiRes();
            if (remaining <= 0.0)
                return {};

            responseEvent.wait (remaining);
        }
    }

    // Set by the node's constructor, cleared by its destructor.
    // The IPC thread only uses it under the lock.
    void setStateChangeNotifier (juce::AsyncUpdater* notifier)
    {
        const std::lock_guard<std::mutex> lock (notifierMutex);
        stateChangeNotifier = notifier;
    }

private:
    std::mutex notifierMutex;
    juce::AsyncUpdater* stateChangeNotifier = nullptr;

    juce::WaitableEvent responseEvent;
    std::mutex responseMutex;
    std::deque<juce::MemoryBlock> responses;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Coordinator)
};

//==============================================================================
class SandboxedPluginNode::SandboxParameter final : public HostedParameter
{
public:
    SandboxParameter (SandboxedPluginNode& ownerIn, int indexIn, juce::String nameIn, float defaultValueIn)
        : owner (ownerIn), index (indexIn), name (std::move (nameIn)), defaultValue (defaultValueIn)
    {
        cached.store (defaultValueIn, std::memory_order_relaxed);
    }

    float getValue() const override { return cached.load (std::memory_order_acquire); }

    // Host to plugin. Safe from any thread.
    void setValue (float newValue) override
    {
        newValue = juce::jlimit (0.0f, 1.0f, newValue);
        cached.store (newValue, std::memory_order_release);
        owner.pushParamValue (index, newValue);
    }

    float getDefaultValue() const override { return defaultValue; }
    juce::String getName (int maximumStringLength) const override { return name.substring (0, maximumStringLength); }
    juce::String getLabel() const override { return {}; }
    juce::String getParameterID() const override { return juce::String (index); }
    bool isAutomatable() const override { return true; }

    // Pure virtual in the base. Parses a normalised float.
    float getValueForText (const juce::String& text) const override
    {
        return juce::jlimit (0.0f, 1.0f, text.getFloatValue());
    }

    // Plugin to host resync. Deliberately skips pushParamValue().
    // The child already has it, or soon will.
    void updateFromProcessor (float value)
    {
        cached.store (value, std::memory_order_release);
        sendValueChangedMessageToListeners (value);
    }

private:
    SandboxedPluginNode& owner;
    int index;
    juce::String name;
    float defaultValue;
    std::atomic<float> cached;
};

//==============================================================================
namespace
{
    juce::AudioChannelSet sandboxChannelSet (int channels)
    {
        if (channels == 1) return juce::AudioChannelSet::mono();
        if (channels == 2) return juce::AudioChannelSet::stereo();
        return juce::AudioChannelSet::discreteChannels (channels);
    }
}

juce::AudioProcessor::BusesProperties SandboxedPluginNode::busesFor (const sandbox::PluginShape& shape)
{
    BusesProperties props;
    for (const auto& bus : shape.inputBuses)
        props.addBus (true, bus.name, sandboxChannelSet (bus.channels), bus.enabled);
    if (shape.numOutputChannels > 0)
        props.addBus (false, "Output", sandboxChannelSet (shape.numOutputChannels), true);
    return props;
}

// Each bus is off or its declared size.
// Asking the child would block a non-message thread.
// The attach ack catches a toggle the plugin refuses.
bool SandboxedPluginNode::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    if (layouts.inputBuses.size() != (int) shape.inputBuses.size())
        return false;

    int total = 0;
    for (int i = 0; i < layouts.inputBuses.size(); ++i)
    {
        const auto& set = layouts.inputBuses.getReference (i);
        if (! set.isDisabled() && set.size() != shape.inputBuses[(size_t) i].channels)
            return false;
        total += set.size();
    }

    return total <= sandbox::maxChannels && layouts.getMainOutputChannels() == shape.numOutputChannels;
}

uint32_t SandboxedPluginNode::enabledInputBusMask() const
{
    uint32_t mask = 0;
    for (int i = 0; i < juce::jmin (getBusCount (true), sandbox::maxInputBuses); ++i)
        if (auto* bus = getBus (true, i); bus != nullptr && bus->isEnabled())
            mask |= 1u << i;
    return mask;
}

SandboxedPluginNode::SandboxedPluginNode (juce::String pathIn, juce::String formatNameIn,
                                          std::unique_ptr<Coordinator> coordinatorIn,
                                          const sandbox::PluginShape& shapeIn)
    : juce::AudioPluginInstance (busesFor (shapeIn))
    , pluginPath (std::move (pathIn))
    , formatName (std::move (formatNameIn))
    , coordinator (std::move (coordinatorIn))
    , shape (shapeIn)
{
    stateChangeNotifier.onUpdate = [this]
    {
        updateHostDisplay (ChangeDetails{}.withNonParameterStateChanged (true));
    };
    coordinator->setStateChangeNotifier (&stateChangeNotifier);
}

bool SandboxedPluginNode::hasCrashed() const noexcept
{
    return coordinator == nullptr || coordinator->crashedFlag.load (std::memory_order_acquire);
}

SandboxedPluginNode::~SandboxedPluginNode()
{
    if (coordinator != nullptr)
        coordinator->setStateChangeNotifier (nullptr);
    stateChangeNotifier.cancelPendingUpdate();

    releaseResources();

    // Kill the worker before deleting its mapped region file.
    coordinator.reset();

    if (regionFile != juce::File())
        regionFile.deleteFile();
}

void SandboxedPluginNode::setupParameters (const std::vector<sandbox::ParamInfo>& params)
{
    for (int i = 0; i < static_cast<int> (params.size()); ++i)
    {
        auto param = std::make_unique<SandboxParameter> (*this, i, params[(size_t) i].name,
                                                          params[(size_t) i].defaultValue);
        paramList.push_back (param.get());
        addHostedParameter (std::move (param));
    }
}

std::unique_ptr<SandboxedPluginNode> SandboxedPluginNode::create (const juce::String& path,
                                                                   const juce::String& formatNameIn,
                                                                   double sampleRate, int blockSize,
                                                                   juce::String& error)
{
    auto coordinator = std::make_unique<Coordinator>();

    const auto executable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);

    // 2000 ms is also JUCE's ping timeout, not load timeout.
    // Crashes are detected within about 2 to 3 seconds.
    //
    // DESIGN NOTE: streamFlags 0, as nothing reads child output.
    // A chatty plugin would block on a full pipe.
    if (! coordinator->launchWorkerProcess (executable, sandbox::commandLineUniqueID, 2000, 0))
    {
        error = "could not launch the plugin sandbox process";
        return nullptr;
    }

    const auto response = coordinator->request (sandbox::encodeLoadPlugin (path, formatNameIn, sampleRate, blockSize),
                                                sandbox::MessageType::loadResult, loadTimeoutMs);

    if (response.isEmpty() || sandbox::peekMessageType (response) != sandbox::MessageType::loadResult)
    {
        error = coordinator->crashedFlag.load (std::memory_order_acquire)
                  ? "plugin sandbox process crashed while loading"
                  : "plugin sandbox process did not respond in time";
        return nullptr;
    }

    const auto result = sandbox::decodeLoadResult (response);

    if (! result.success)
    {
        error = result.error;
        return nullptr;
    }

    auto shape = result.shape;
    shape.numOutputChannels = juce::jlimit (0, sandbox::maxChannels, shape.numOutputChannels);

    // The first attach turns overflow buses off in the child.
    int enabledChannels = 0;
    for (auto& bus : shape.inputBuses)
    {
        if (bus.enabled && enabledChannels + bus.channels > sandbox::maxChannels)
            bus.enabled = false;
        enabledChannels += bus.enabled ? bus.channels : 0;
    }

    auto node = std::unique_ptr<SandboxedPluginNode> (
        new SandboxedPluginNode (path, formatNameIn, std::move (coordinator), shape));
    node->setRateAndBufferSizeDetails (sampleRate, blockSize);
    node->pluginName = result.name;
    node->manufacturerName = result.vendor;
    node->setupParameters (result.params);

    return node;
}

void SandboxedPluginNode::fillInPluginDescription (juce::PluginDescription& desc) const
{
    desc.name = pluginName;
    desc.manufacturerName = manufacturerName;
    // The real format, not a "sandboxed" one.
    // NodeDescriptor's `sandboxed` flag decides the reload path.
    desc.pluginFormatName = formatName;
    desc.fileOrIdentifier = pluginPath;
    desc.numInputChannels = getTotalNumInputChannels();
    desc.numOutputChannels = getTotalNumOutputChannels();
    desc.isInstrument = shape.isInstrument;
}

void SandboxedPluginNode::prepareToPlay (double newSampleRate, int newBlockSize)
{
    setRateAndBufferSizeDetails (newSampleRate, newBlockSize);

    // Gates processBlock() while the region is rebuilt.
    attached.store (false, std::memory_order_release);
    pendingSlotOutstanding = false;

    // Every early return then reports no stale latency.
    setLatencySamples (0);

    // Matches the reset of `attached`.
    outputGain.reset (newSampleRate, declickSeconds);
    outputGain.setCurrentAndTargetValue (0.0f);

    if (hasCrashed())
        return;   // nothing to attach to, restartPlugin() recovers

    const int newMaxBlockSize = juce::jmax (newBlockSize, 64);
    // Enabled buses in bus order, the layout both sides use.
    regionChannels = juce::jmin (sandbox::maxChannels, juce::jmax (getTotalNumInputChannels(), getTotalNumOutputChannels()));
    const auto totalSize = sandbox::regionSizeFor (static_cast<int> (paramList.size()), newMaxBlockSize, regionChannels);

    if (regionFile == juce::File())
        regionFile = juce::File::createTempFile (".loomsandbox");

    // Open before attach, so the worker shares this object.
    if (! wakeEvent.open (sandbox::wakeEventNameFor (regionFile)))
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: no wake event, the worker will poll");

    const juce::MemoryBlock zeroed (totalSize, true);
    if (! regionFile.replaceWithData (zeroed.getData(), zeroed.getSize()))
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: failed to create shared memory file");
        return;
    }

    mapping = std::make_unique<juce::MemoryMappedFile> (regionFile, juce::MemoryMappedFile::readWrite);

    if (mapping->getData() == nullptr || mapping->getSize() < totalSize)
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: failed to map shared memory file");
        mapping.reset();
        return;
    }

    regionView = std::make_unique<sandbox::RegionView> (
        sandbox::RegionView::createNew (mapping->getData(), static_cast<int> (paramList.size()), newMaxBlockSize,
                                        regionChannels));
    regionMaxBlockSize = newMaxBlockSize;

    // Frame size equals the region's block size: the device buffer.
    frameSize = newMaxBlockSize;
    frameInput.setSize (regionChannels, frameSize, false, true, true);
    frameOutput.setSize (regionChannels, frameSize, false, true, true);
    frameInput.clear();
    frameOutput.clear();
    frameMidiIn.ensureSize (sandbox::midiAreaBytes);
    frameMidiOut.ensureSize (sandbox::midiAreaBytes * 2);
    scratchMidiOut.ensureSize (sandbox::midiAreaBytes * 2);
    carriedMidiIn.ensureSize (carryBytesLimit + 64);
    carriedMidiOut.ensureSize (carryBytesLimit + 64);
    frameMidiIn.clear();
    frameMidiOut.clear();
    carriedMidiIn.clear();
    carriedMidiOut.clear();
    frameTransport = {};
    frameFill = 0;
    frameHealthy = false;

    // Seed cached values so the child's first block has them.
    for (size_t i = 0; i < paramList.size(); ++i)
        regionView->param (static_cast<int> (i)).store (paramList[i]->getValue(), std::memory_order_relaxed);

    const auto response = coordinator->request (
        sandbox::encodeAttachSharedMemory (regionFile.getFullPathName(), static_cast<int> (paramList.size()),
                                           newMaxBlockSize, regionChannels, newSampleRate, enabledInputBusMask()),
        sandbox::MessageType::attachAck, attachTimeoutMs);

    if (response.isEmpty() || sandbox::peekMessageType (response) != sandbox::MessageType::attachAck)
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: worker failed to attach shared memory");
        return;
    }

    const auto ack = sandbox::decodeAttachAck (response);
    if (! ack.success)
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: worker failed to attach shared memory");
        return;
    }

    // Mismatched channels would feed buses the wrong audio.
    if (ack.numInputChannels != getTotalNumInputChannels())
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::prepareToPlay: the plugin refused the input bus layout");
        return;
    }

    // Plugin latency plus our one frame of buffering.
    setLatencySamples (ack.latencySamples + frameSize);

    attached.store (true, std::memory_order_release);
}

void SandboxedPluginNode::releaseResources()
{
    attached.store (false, std::memory_order_release);
}

void SandboxedPluginNode::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // RT safe: memcpy plus a bounded spin per full frame.
    // MIDI buffers were sized in prepareToPlay.
    if (hasCrashed() || ! attached.load (std::memory_order_acquire))
    {
        // Recover on a clean frame boundary, not a half-filled one.
        frameFill = 0;
        frameInput.clear();
        frameOutput.clear();
        frameMidiIn.clear();
        frameMidiOut.clear();
        carriedMidiIn.clear();
        carriedMidiOut.clear();
        frameHealthy = false;
        midi.clear();
        rampGainTo (buffer, 0.0f);
        return;
    }

    const int channels = juce::jmin (buffer.getNumChannels(), frameInput.getNumChannels());
    int done = 0;
    scratchMidiOut.clear();

    // A loop, since blocks may exceed the prepared maximum.
    while (done < buffer.getNumSamples())
    {
        const int n = juce::jmin (buffer.getNumSamples() - done, frameSize - frameFill);

        // Transport as of the frame's first sample.
        if (frameFill == 0)
            if (auto* hostPlayHead = getPlayHead())
                frameTransport = sandbox::packTransport (hostPlayHead->getPosition());

        for (int ch = 0; ch < channels; ++ch)
        {
            frameInput.copyFrom (ch, frameFill, buffer, ch, done, n);
            buffer.copyFrom (ch, done, frameOutput, ch, frameFill, n);
        }

        // MIDI in and out both stay aligned with the audio.
        if (shape.acceptsMidi)
            for (auto it = midi.findNextSamplePosition (done); it != midi.cend(); ++it)
            {
                const auto meta = *it;
                if (meta.samplePosition >= done + n)
                    break;
                frameMidiIn.addEvent (meta.data, meta.numBytes, frameFill + (meta.samplePosition - done));
            }

        if (shape.producesMidi)
            for (auto it = frameMidiOut.findNextSamplePosition (frameFill); it != frameMidiOut.cend(); ++it)
            {
                const auto meta = *it;
                if (meta.samplePosition >= frameFill + n)
                    break;
                scratchMidiOut.addEvent (meta.data, meta.numBytes, done + (meta.samplePosition - frameFill));
            }

        frameFill += n;
        done      += n;

        if (frameFill == frameSize)
        {
            runFrameRoundTrip();   // fills frameOutput/frameMidiOut, sets frameHealthy
            frameFill = 0;
        }
    }

    // Swap, not copy: no allocation.
    midi.swapWith (scratchMidiOut);

    // frameHealthy picks the ramp target.
    rampGainTo (buffer, frameHealthy ? 1.0f : 0.0f);
}

void SandboxedPluginNode::carryStateEvents (const juce::MidiBuffer& from, juce::MidiBuffer& into) noexcept
{
    int used = 0;
    for (const auto meta : into)
        used += meta.numBytes + 8;

    for (const auto meta : from)
    {
        const bool noteOn = meta.numBytes == 3 && (meta.data[0] & 0xF0) == 0x90 && meta.data[2] != 0;
        if (noteOn || meta.numBytes <= 0)
            continue;

        // Note Offs fit before CC bursts when room runs out.
        const bool noteOff = meta.numBytes == 3 && ((meta.data[0] & 0xF0) == 0x80 || (meta.data[0] & 0xF0) == 0x90);
        const int need = meta.numBytes + 8;
        if (used + need > (noteOff ? carryBytesLimit : carryBytesLimit / 2))
            continue;

        into.addEvent (meta.data, meta.numBytes, 0);
        used += need;
    }
}

void SandboxedPluginNode::runFrameRoundTrip()
{
    // RT safe: no locks, allocation or blocking calls.
    // Only shared atomics and a wall-clock bounded spin.
    auto& header = *regionView->header;

    if (pendingSlotOutstanding)
    {
        // Reclaim an abandoned slot only once confirmed consumed.
        // Earlier would race the child's writes.
        if (static_cast<sandbox::SlotState> (header.state.load (std::memory_order_acquire))
            == sandbox::SlotState::processed)
        {
            // Late audio is stale. Keep Note Offs and pedals.
            // Not scratchMidiOut: it holds this block's output so far.
            // frameMidiOut is fully consumed by now.
            frameMidiOut.clear();
            sandbox::readMidiArea (regionView->midiOut(), header.midiOutBytes.load (std::memory_order_relaxed),
                                   frameMidiOut, frameSize - 1);
            carryStateEvents (frameMidiOut, carriedMidiOut);
            frameMidiOut.clear();

            header.state.store (static_cast<uint32_t> (sandbox::SlotState::empty), std::memory_order_release);
            pendingSlotOutstanding = false;
        }
        else
        {
            // Never returned means hung. Realtime only.
            if (stateRequestInFlight.load (std::memory_order_acquire))
                stallStartMs = juce::Time::getMillisecondCounterHiRes();
            else if (! isNonRealtime()
                     && juce::Time::getMillisecondCounterHiRes() - stallStartMs > hungWorkerMs)
                coordinator->crashedFlag.store (true, std::memory_order_release);

            // Not sent: carry its state events to the next frame.
            carryStateEvents (frameMidiIn, carriedMidiIn);
            frameOutput.clear();
            frameMidiIn.clear();
            frameMidiOut.clear();
            frameMidiOut.addEvents (carriedMidiOut, 0, -1, 0);
            carriedMidiOut.clear();
            frameHealthy = false;
            return;
        }
    }

    const int numChannels = juce::jmin (frameInput.getNumChannels(), regionChannels);
    const int numSamples = juce::jmin (frameSize, regionMaxBlockSize);

    for (int ch = 0; ch < numChannels; ++ch)
        std::memcpy (regionView->channel (ch), frameInput.getReadPointer (ch), static_cast<size_t> (numSamples) * sizeof (float));

    header.numChannels.store (numChannels, std::memory_order_relaxed);
    header.numSamples.store (numSamples, std::memory_order_relaxed);
    // Carried events go first, at sample 0.
    const int carriedBytes = sandbox::writeMidiArea (regionView->midiIn(), carriedMidiIn);
    carriedMidiIn.clear();
    const int frameBytes = sandbox::writeMidiArea (regionView->midiIn() + carriedBytes, frameMidiIn,
                                                   sandbox::midiAreaBytes - carriedBytes);
    header.midiInBytes.store (carriedBytes + frameBytes, std::memory_order_relaxed);
    header.transport = frameTransport;
    frameMidiIn.clear();
    // seq_cst pairs with RegionHeader::workerWaiting.
    // SetEvent is skipped while the worker still spins.
    header.state.store (static_cast<uint32_t> (sandbox::SlotState::filled), std::memory_order_seq_cst);
    if (header.workerWaiting.load (std::memory_order_seq_cst) != 0)
        wakeEvent.signal();

    const bool offline = isNonRealtime();
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + (offline ? nonRealtimeSpinBudgetMs : spinBudgetMs);

    for (;;)
    {
        if (static_cast<sandbox::SlotState> (header.state.load (std::memory_order_acquire)) == sandbox::SlotState::processed)
            break;

        // Offline: no deadline, so yield the core to the worker.
        if (offline)
            juce::Thread::yield();
        else
            _mm_pause();   // be a polite spinner toward the sibling hyperthread

        if (juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            // Dead or slow. Stay silent rather than block longer.
            pendingSlotOutstanding = true;
            stallStartMs = juce::Time::getMillisecondCounterHiRes();
            frameOutput.clear();
            frameMidiOut.clear();
            frameMidiOut.addEvents (carriedMidiOut, 0, -1, 0);
            carriedMidiOut.clear();
            frameHealthy = false;
            return;
        }
    }

    for (int ch = 0; ch < numChannels; ++ch)
        std::memcpy (frameOutput.getWritePointer (ch), regionView->channel (ch), static_cast<size_t> (numSamples) * sizeof (float));

    frameMidiOut.clear();
    frameMidiOut.addEvents (carriedMidiOut, 0, -1, 0);
    carriedMidiOut.clear();
    sandbox::readMidiArea (regionView->midiOut(), header.midiOutBytes.load (std::memory_order_relaxed), frameMidiOut,
                           frameSize - 1);

    header.state.store (static_cast<uint32_t> (sandbox::SlotState::empty), std::memory_order_release);

    // processBlock ramps the output per sub-block.
    frameHealthy = true;
}

void SandboxedPluginNode::rampGainTo (juce::AudioBuffer<float>& buffer, float target) noexcept
{
    outputGain.setTargetValue (target);

    const int numCh = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    if (! outputGain.isSmoothing())
    {
        const float g = outputGain.getTargetValue();
        if (g != 1.0f)
            for (int ch = 0; ch < numCh; ++ch)
                juce::FloatVectorOperations::multiply (buffer.getWritePointer (ch), g, numSamples);
        return;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        const float g = outputGain.getNextValue();

        for (int ch = 0; ch < numCh; ++ch)
            buffer.getWritePointer (ch)[i] *= g;
    }
}

// DESIGN NOTE: state needs a live child, not `attached`.
// Projects can load before the graph is prepared.
// A dead or silent child returns the last seen state.
// An empty blob would erase the saved patch.
void SandboxedPluginNode::getStateInformation (juce::MemoryBlock& destData)
{
    if (hasCrashed())
    {
        destData = lastKnownState;
        return;
    }

    stateRequestInFlight.store (true, std::memory_order_release);
    const auto response = coordinator->request (sandbox::encodeSimpleMessage (sandbox::MessageType::getState),
                                                sandbox::MessageType::stateResult, stateTimeoutMs);
    stateRequestInFlight.store (false, std::memory_order_release);

    if (response.isEmpty())
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::getStateInformation: no response from the sandbox worker");
        destData = lastKnownState;
        return;
    }

    destData = sandbox::decodeStateResult (response);
    lastKnownState = destData;
}

void SandboxedPluginNode::setStateInformation (const void* data, int sizeInBytes)
{
    if (sizeInBytes <= 0)
        return;

    const juce::MemoryBlock state (data, static_cast<size_t> (sizeInBytes));
    lastKnownState = state;

    if (hasCrashed())
        return;

    stateRequestInFlight.store (true, std::memory_order_release);
    const auto response = coordinator->request (sandbox::encodeSetState (state),
                                                sandbox::MessageType::setStateAck, stateTimeoutMs);
    stateRequestInFlight.store (false, std::memory_order_release);

    if (response.isEmpty())
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::setStateInformation: no response from the sandbox worker");
        return;
    }

    const auto ack = sandbox::decodeSetStateAck (response);
    if (! ack.success)
        return;

    // Resync parameter caches, or knobs show pre-load values.
    // Write the region too.
    // Else the pump pushes old values over the loaded state.
    for (size_t i = 0; i < paramList.size() && i < ack.currentValues.size(); ++i)
    {
        paramList[i]->updateFromProcessor (ack.currentValues[i]);
        pushParamValue (static_cast<int> (i), ack.currentValues[i]);
    }
}

void SandboxedPluginNode::simulateCrash()
{
    if (hasCrashed())
        return;

    coordinator->sendMessageToWorker (sandbox::encodeSimpleMessage (sandbox::MessageType::simulateCrash));
}

void SandboxedPluginNode::simulateStateChange()
{
    if (! hasCrashed())
        coordinator->sendMessageToWorker (sandbox::encodeSimpleMessage (sandbox::MessageType::simulateStateChange));
}

std::vector<float> SandboxedPluginNode::getCachedParamValues() const
{
    std::vector<float> values;
    values.reserve (paramList.size());
    for (auto* p : paramList)
        values.push_back (p->getValue());
    return values;
}

void SandboxedPluginNode::applyCachedParamValues (const std::vector<float>& values)
{
    for (size_t i = 0; i < paramList.size() && i < values.size(); ++i)
        paramList[i]->updateFromProcessor (values[i]);
}

void SandboxedPluginNode::pushParamValue (int index, float value) noexcept
{
    if (attached.load (std::memory_order_acquire) && regionView != nullptr)
        regionView->param (index).store (value, std::memory_order_relaxed);
}

} // namespace loom
