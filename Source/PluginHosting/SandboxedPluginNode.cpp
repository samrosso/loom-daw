#include "SandboxedPluginNode.h"

#include <cstring>
#include <deque>
#include <immintrin.h>

namespace loom
{

//==============================================================================
// The coordinator half of the control channel — owns the actual
// juce::ChildProcessCoordinator connection and turns its background-thread
// callbacks into a blocking request() the message thread can call,
// matching this project's existing PluginScanner::scanIsolated precedent for
// "block the message thread, never the audio thread" (see its class
// comment).
class SandboxedPluginNode::Coordinator final : public juce::ChildProcessCoordinator
{
public:
    Coordinator() = default;

    // Set from handleConnectionLost(), read by the node on any thread.
    std::atomic<bool> crashedFlag { false };

    void handleMessageFromWorker (const juce::MemoryBlock& mb) override
    {
        {
            const std::lock_guard<std::mutex> lock (responseMutex);
            responses.push_back (mb);
        }
        responseEvent.signal();
    }

    // "Probably a background thread" per juce::ChildProcessCoordinator's own
    // doc comment. The worker process just died (or was killed) — that's
    // this project's actual crash signal (§8 M9's acceptance criterion).
    void handleConnectionLost() override
    {
        crashedFlag.store (true, std::memory_order_release);

        // Unblocks anything mid-request() so a load/attach/state call in
        // flight when the child dies fails promptly instead of sitting out
        // its full timeout.
        responseEvent.signal();
    }

    // Sends `message`, then blocks for up to timeoutMs for the worker's
    // reply of type `expected`. Returns an empty block on timeout, on a send
    // failure, or once handleConnectionLost() has fired; callers treat that
    // the same as an explicit failure reply.
    //
    // DESIGN NOTE: a request that timed out still gets its reply later. The
    // old single-slot wait handed that late reply to the *next* request,
    // whose type check then failed, and its own reply poisoned the one after
    // it: one slow attach or state call made every later state save fail.
    // Replies are now queued, anything left over is dropped before sending,
    // and only a reply of the expected type ends the wait. A late reply of
    // the same type as the new request can still win; the worker answers in
    // order, so it is at worst the previous answer to the same question.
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

private:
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

    // Host -> plugin direction (the UI/API changing this parameter). Only
    // touches the cache and forwards to the live child if attached — safe
    // to call from any thread, matching AudioProcessorParameter::setValue's
    // own contract.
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

    // AudioProcessorParameter::getValueForText is pure virtual, unlike
    // getText (which has a usable default) — this class has no remote-GUI/
    // text-entry affordance to begin with (see SandboxedPluginNode's own
    // DESIGN NOTE), so this is a best-effort fallback (parse as a plain
    // normalised float) rather than a real round trip through the child's
    // hosted plugin, matching this class's already-accepted scope boundary.
    float getValueForText (const juce::String& text) const override
    {
        return juce::jlimit (0.0f, 1.0f, text.getFloatValue());
    }

    // Plugin -> host direction: resyncing after a setStateInformation()
    // round trip (see SandboxedPluginNode::setStateInformation's comment)
    // or applying a restarted node's prior value (see
    // applyCachedParamValues()). Deliberately doesn't call
    // owner.pushParamValue() itself — in both call sites the value either
    // just came from the child, or is about to be pushed to it by
    // prepareToPlay()'s own seeding loop, so forwarding it here too would
    // just be a redundant (harmless, but pointless) round trip.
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
    if (shape.numInputChannels > 0)
        props.addBus (true, "Input", sandboxChannelSet (shape.numInputChannels), true);
    if (shape.numOutputChannels > 0)
        props.addBus (false, "Output", sandboxChannelSet (shape.numOutputChannels), true);
    return props;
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
}

bool SandboxedPluginNode::hasCrashed() const noexcept
{
    return coordinator == nullptr || coordinator->crashedFlag.load (std::memory_order_acquire);
}

SandboxedPluginNode::~SandboxedPluginNode()
{
    releaseResources();

    // ~ChildProcessCoordinator() kills the worker process — do this before
    // deleting the shared-memory file the (about to be killed) worker might
    // still be mapping, since a worker whose region file has vanished under
    // it out-of-order shouldn't corrupt anything (it's about to die
    // anyway), but there's no reason to invite that race.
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

    // This timeout also governs how long ChildProcessPingThread (juce_
    // ConnectedChildProcess.cpp) waits before treating a missed ping as a
    // dead worker - its countdown is timeoutMs/1000 + 1 one-second ping
    // cycles, so 2000 here means crashed nodes get detected (hasCrashed()
    // flips true) within roughly 2-3 seconds, not this call's own load
    // timeout. Confirmed by reading that source rather than assuming -
    // it's the same parameter for both purposes.
    //
    // DESIGN NOTE: streamFlags 0. The default asks JUCE to pipe the child's
    // stdout/stderr, and nothing here ever reads that pipe: a plugin that
    // printed past the pipe's buffer blocked forever in its write.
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
    shape.numInputChannels = juce::jlimit (0, sandbox::maxChannels, shape.numInputChannels);
    shape.numOutputChannels = juce::jlimit (0, sandbox::maxChannels, shape.numOutputChannels);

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
    // The *real* underlying format (VST3/CLAP), not some third "sandboxed"
    // format string — reload logic (PluginHost::formatNameForPath) works
    // off the file path regardless, and NodeDescriptor's own separate
    // `sandboxed` flag (§7, ProjectState.cpp) is what actually decides
    // whether a future reload goes through this class or an in-process
    // AudioPluginInstance — see ProjectController::reloadLivePluginNodes.
    desc.pluginFormatName = formatName;
    desc.fileOrIdentifier = pluginPath;
    desc.numInputChannels = getTotalNumInputChannels();
    desc.numOutputChannels = getTotalNumOutputChannels();
    desc.isInstrument = shape.isInstrument;
}

void SandboxedPluginNode::prepareToPlay (double newSampleRate, int newBlockSize)
{
    setRateAndBufferSizeDetails (newSampleRate, newBlockSize);

    // Gate processBlock() while the region is (re)built below — see this
    // class's processBlock() comment for why a stale `attached == true`
    // pointing at a region mid-replacement would be unsafe.
    attached.store (false, std::memory_order_release);
    pendingSlotOutstanding = false;

    // latency-compensation pass: reset to 0 unconditionally up front rather
    // than only on the failure branches below, so every early-return path
    // (crashed, region-file creation failure, mapping failure, a failed
    // attachAck) uniformly leaves this node reporting no latency instead of
    // a stale value from a previous, now-gone attach — matching the same
    // "not really processing -> report nothing rather than something wrong"
    // stance rampGainTo()'s silence-on-failure already takes for audio.
    setLatencySamples (0);

    // M10: matches attached's own reset above — see outputGain's own
    // comment in the header for why 0 is always the right starting point
    // here, not just "whatever it happened to be before".
    outputGain.reset (newSampleRate, declickSeconds);
    outputGain.setCurrentAndTargetValue (0.0f);

    if (hasCrashed())
        return;   // nothing to attach to — see restartPlugin()'s comment for the actual recovery path

    const int newMaxBlockSize = juce::jmax (newBlockSize, 64);
    regionChannels = juce::jmin (sandbox::maxChannels, juce::jmax (shape.numInputChannels, shape.numOutputChannels));
    const auto totalSize = sandbox::regionSizeFor (static_cast<int> (paramList.size()), newMaxBlockSize, regionChannels);

    if (regionFile == juce::File())
        regionFile = juce::File::createTempFile (".loomsandbox");

    // Before the attach request, so the worker opens this same object.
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

    // One frame == the shared region's block size == the device buffer
    // (never the sub-block). Same jmax(.., 64) floor the region itself
    // uses, so the frame and the region always agree on size.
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

    // Seed the region with every parameter's current cached value so the
    // child's very first block already reflects it — matters both for a
    // freshly-loaded plugin whose defaultValue differs from the region's
    // zero-filled starting state, and for restartPlugin()'s replacement
    // node, whose SandboxParameters were already primed via
    // applyCachedParamValues() before this ever runs.
    for (size_t i = 0; i < paramList.size(); ++i)
        regionView->param (static_cast<int> (i)).store (paramList[i]->getValue(), std::memory_order_relaxed);

    const auto response = coordinator->request (
        sandbox::encodeAttachSharedMemory (regionFile.getFullPathName(), static_cast<int> (paramList.size()),
                                           newMaxBlockSize, regionChannels),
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

    // latency-compensation pass: the real underlying plugin's latency,
    // queried worker-side right after its own prepareToPlay() — see
    // encodeAttachAck's comment. AudioProcessorGraph reads this back via
    // getLatencySamples() to insert its own automatic per-path delay
    // compensation, the same mechanism the in-process CLAP/VST3 paths feed.
    //
    // The real plugin's own latency plus our one-frame buffering delay.
    // AudioProcessorGraph's automatic per-path delay compensation, surfaced
    // to Settings > Audio via getTotalLatencySamples(), aligns parallel
    // paths against the combined figure.
    setLatencySamples (ack.latencySamples + frameSize);

    attached.store (true, std::memory_order_release);
}

void SandboxedPluginNode::releaseResources()
{
    attached.store (false, std::memory_order_release);
}

void SandboxedPluginNode::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // §2.3: no allocation / lock / throw / syscall. Everything here is
    // memcpy between two preallocated buffers plus, once per full frame,
    // runFrameRoundTrip()'s bounded spin. The MIDI buffers were all
    // ensureSize()d in prepareToPlay.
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

    // The while loop (rather than a single copy) also covers a device
    // handing us more samples than the prepared maximum: it just spans
    // several frames instead of truncating.
    while (done < buffer.getNumSamples())
    {
        const int n = juce::jmin (buffer.getNumSamples() - done, frameSize - frameFill);

        // The hosted plugin sees the transport as it was when its frame
        // began, the same position the frame's first sample was played at.
        if (frameFill == 0)
            if (auto* hostPlayHead = getPlayHead())
                frameTransport = sandbox::packTransport (hostPlayHead->getPosition());

        for (int ch = 0; ch < channels; ++ch)
        {
            frameInput.copyFrom (ch, frameFill, buffer, ch, done, n);
            buffer.copyFrom (ch, done, frameOutput, ch, frameFill, n);
        }

        // MIDI follows the audio: input events land at their frame offset,
        // and the previous frame's output events for this slice come out
        // at the matching sample.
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

    // Swap rather than copy: no allocation, and the input MIDI is already
    // in the frame.
    midi.swapWith (scratchMidiOut);

    // The declick ramp now rides the outgoing slice once per sub-block,
    // which is what outputGain being a SmoothedValue already wants. The
    // choice of target comes from frameHealthy, not from which return path
    // ran.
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

        // Note Offs first in line for the room left: a burst of CCs past
        // the limit is dropped before an Off is.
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
    // §2.3: nothing here may allocate, lock, throw, or perform a (blocking)
    // syscall. Everything below only ever touches std::atomics in the
    // shared region plus a wall-clock-bounded spin — see this class's own
    // header comment and PluginSandboxProtocol.h's for why a bounded spin,
    // not a lock or a blocking wait on a cross-process handle, is the
    // closest this milestone's whole premise (depending on another
    // process's timing from inside processBlock()) can actually get to
    // that rule, and why a single-slot handshake rather than a deeper ring
    // is what's implemented.
    auto& header = *regionView->header;

    if (pendingSlotOutstanding)
    {
        // A previous block's wait gave up before the child finished it.
        // Only reclaim the slot once it's positively confirmed consumed —
        // touching it any earlier would race with the child still writing
        // to it. Every block until then just stays silent.
        if (static_cast<sandbox::SlotState> (header.state.load (std::memory_order_acquire))
            == sandbox::SlotState::processed)
        {
            // The late frame's audio is stale, but its Note Offs and pedal
            // changes still have to reach the receiver.
            scratchMidiOut.clear();
            sandbox::readMidiArea (regionView->midiOut(), header.midiOutBytes.load (std::memory_order_relaxed),
                                   scratchMidiOut, frameSize - 1);
            carryStateEvents (scratchMidiOut, carriedMidiOut);
            scratchMidiOut.clear();

            header.state.store (static_cast<uint32_t> (sandbox::SlotState::empty), std::memory_order_release);
            pendingSlotOutstanding = false;
        }
        else
        {
            // A worker that never hands the slot back is hung, not slow.
            // Realtime only: offline rendering has its own 2 s spin budget.
            if (! isNonRealtime()
                && juce::Time::getMillisecondCounterHiRes() - stallStartMs > hungWorkerMs)
                coordinator->crashedFlag.store (true, std::memory_order_release);

            // Not sent: keep its Note Offs and controller changes for the
            // next frame the child does take.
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
    // Carried events go first, at sample 0, ahead of this frame's own.
    const int carriedBytes = sandbox::writeMidiArea (regionView->midiIn(), carriedMidiIn);
    carriedMidiIn.clear();
    const int frameBytes = sandbox::writeMidiArea (regionView->midiIn() + carriedBytes, frameMidiIn,
                                                   sandbox::midiAreaBytes - carriedBytes);
    header.midiInBytes.store (carriedBytes + frameBytes, std::memory_order_relaxed);
    header.transport = frameTransport;
    frameMidiIn.clear();
    // seq_cst pairs with the worker's workerWaiting store/recheck, see
    // RegionHeader::workerWaiting. The SetEvent is a non-blocking syscall,
    // skipped while the worker is still spinning (SandboxWakeEvent.h's
    // DESIGN NOTE).
    header.state.store (static_cast<uint32_t> (sandbox::SlotState::filled), std::memory_order_seq_cst);
    if (header.workerWaiting.load (std::memory_order_seq_cst) != 0)
        wakeEvent.signal();

    const bool offline = isNonRealtime();
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + (offline ? nonRealtimeSpinBudgetMs : spinBudgetMs);

    for (;;)
    {
        if (static_cast<sandbox::SlotState> (header.state.load (std::memory_order_acquire)) == sandbox::SlotState::processed)
            break;

        // Offline (song export) there is no audio deadline to protect, so
        // give the core back to the worker process instead of burning it.
        if (offline)
            juce::Thread::yield();
        else
            _mm_pause();   // be a polite spinner toward the sibling hyperthread

        if (juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            // The child is either dead (handleConnectionLost() will catch
            // that independently, on the control channel) or just running
            // behind — either way, this one block stays silent rather than
            // blocking the audio thread any further.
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

    // The round trip completed. The thin processBlock rides the declick
    // ramp on the outgoing slice per sub-block instead.
    frameHealthy = true;
}

void SandboxedPluginNode::rampGainTo (juce::AudioBuffer<float>& buffer, float target) noexcept
{
    outputGain.setTargetValue (target);

    const int numCh = buffer.getNumChannels();
    const int numSamples = buffer.getNumSamples();

    for (int i = 0; i < numSamples; ++i)
    {
        const float g = outputGain.getNextValue();

        for (int ch = 0; ch < numCh; ++ch)
            buffer.getWritePointer (ch)[i] *= g;
    }
}

// DESIGN NOTE: state crosses the control channel only, so it needs a live
// child but not the shared-memory attach. Both calls used to require
// `attached`, which a node only gets from prepareToPlay(): a project loaded
// before the graph was prepared (no audio device yet) silently dropped every
// sandboxed plugin's saved state, and the next save wrote an empty blob over
// it. Saving while the child is crashed or unresponsive returns the last
// state this node saw instead of an empty one, for the same reason:
// ProjectController stores whatever comes back, and empty erases the patch.
void SandboxedPluginNode::getStateInformation (juce::MemoryBlock& destData)
{
    if (hasCrashed())
    {
        destData = lastKnownState;
        return;
    }

    const auto response = coordinator->request (sandbox::encodeSimpleMessage (sandbox::MessageType::getState),
                                                sandbox::MessageType::stateResult, stateTimeoutMs);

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

    const auto response = coordinator->request (sandbox::encodeSetState (state),
                                                sandbox::MessageType::setStateAck, stateTimeoutMs);

    if (response.isEmpty())
    {
        juce::Logger::writeToLog ("SandboxedPluginNode::setStateInformation: no response from the sandbox worker");
        return;
    }

    const auto ack = sandbox::decodeSetStateAck (response);
    if (! ack.success)
        return;

    // Resync every SandboxParameter's cache from what the plugin actually
    // ended up with — same reason ClapPluginInstance::setStateInformation
    // resyncs its own ClapParameters after a CLAP state load (see its
    // comment): without this, getValue()/the UI's macro knobs would keep
    // showing whatever was cached before the state changed.
    //
    // The region gets the new values too. The worker already wrote them
    // there under its plugin lock (handleSetState); writing them here as
    // well keeps the host's own view in step. Without either write, the
    // pump saw the region's old values as a fresh host edit and pushed them
    // straight back over the loaded state.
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
