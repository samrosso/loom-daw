#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

namespace loom::sandbox
{

/**
    Wire protocol between SandboxedPluginNode and PluginSandboxWorker.

    Control channel: ChildProcessCoordinator messages. Nothing audio-rate.
    Audio channel: lock-free handshake in a memory-mapped temp file.

    DESIGN NOTE: a single slot, not a multi-slot SPSC ring.
    processBlock() needs this block's output before returning.
    A deeper ring only helps with look-ahead latency.
    The producer refills only a confirmed consumed slot.
*/

//==============================================================================
// Control channel

enum class MessageType : uint32_t
{
    loadPlugin = 1,          // coordinator -> worker.
    loadResult = 2,          // worker -> coordinator.
    attachSharedMemory = 3,  // coordinator -> worker.
    attachAck = 4,           // worker -> coordinator.
    getState = 5,            // coordinator -> worker.
    stateResult = 6,         // worker -> coordinator.
    setState = 7,            // coordinator -> worker.
    setStateAck = 8,         // worker -> coordinator.
    simulateCrash = 9,       // coordinator -> worker No reply.
    stateChanged = 10,
    simulateStateChange = 11,
};

// Returns 0 for a malformed or empty block.
// IPC input is not trusted.
inline MessageType peekMessageType (const juce::MemoryBlock& mb)
{
    if (mb.getSize() < sizeof (uint32_t))
        return static_cast<MessageType> (0);

    juce::MemoryInputStream in (mb, false);
    return static_cast<MessageType> (static_cast<uint32_t> (in.readInt()));
}

struct ParamInfo
{
    juce::String name;
    float defaultValue = 0.0f;   // host-normalised [0, 1], matching AudioProcessorParameter's convention
};

//--- coordinator -> worker ---------------------------------------------------

inline juce::MemoryBlock encodeLoadPlugin (const juce::String& path, const juce::String& formatName,
                                           double sampleRate, int blockSize)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::loadPlugin));
    out.writeString (path);
    out.writeString (formatName);
    out.writeDouble (sampleRate);
    out.writeInt (blockSize);
    return mb;
}

struct LoadPluginRequest { juce::String path, formatName; double sampleRate; int blockSize; };

inline LoadPluginRequest decodeLoadPlugin (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();   // MessageType, already consumed by the caller's dispatch
    LoadPluginRequest r;
    r.path = in.readString();
    r.formatName = in.readString();
    r.sampleRate = in.readDouble();
    r.blockSize = in.readInt();
    return r;
}

// Bit i set: input bus i enabled. Applied before prepareToPlay.
inline juce::MemoryBlock encodeAttachSharedMemory (const juce::String& filePath, int numParams, int maxBlockSize,
                                                   int numChannels, double sampleRate, uint32_t enabledInputBuses)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::attachSharedMemory));
    out.writeString (filePath);
    out.writeInt (numParams);
    out.writeInt (maxBlockSize);
    out.writeInt (numChannels);
    out.writeDouble (sampleRate);
    out.writeInt (static_cast<int> (enabledInputBuses));
    return mb;
}

struct AttachSharedMemoryRequest
{
    juce::String filePath;
    int numParams;
    int maxBlockSize;
    int numChannels;
    double sampleRate;
    uint32_t enabledInputBuses;
};

inline AttachSharedMemoryRequest decodeAttachSharedMemory (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    AttachSharedMemoryRequest r;
    r.filePath = in.readString();
    r.numParams = in.readInt();
    r.maxBlockSize = in.readInt();
    r.numChannels = in.readInt();
    r.sampleRate = in.readDouble();
    r.enabledInputBuses = static_cast<uint32_t> (in.readInt());
    return r;
}

inline juce::MemoryBlock encodeSimpleMessage (MessageType type)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (type));
    return mb;
}

inline juce::MemoryBlock encodeSetState (const juce::MemoryBlock& state)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::setState));
    out.writeInt (static_cast<int> (state.getSize()));
    out.write (state.getData(), state.getSize());
    return mb;
}

// Clamps a wire count to what the stream still holds.
// Corrupt messages would otherwise cause huge allocations.
inline int clampedWireCount (juce::MemoryInputStream& in, int count, int minBytesEach = 1)
{
    const auto remaining = juce::jmax ((juce::int64) 0, in.getNumBytesRemaining());
    return (int) juce::jlimit ((juce::int64) 0, remaining / juce::jmax (1, minBytesEach), (juce::int64) count);
}

inline juce::MemoryBlock decodeBlob (juce::MemoryInputStream& in)
{
    const auto size = clampedWireCount (in, in.readInt());
    juce::MemoryBlock blob ((size_t) size);
    if (size > 0)
        in.read (blob.getData(), size);
    return blob;
}

inline juce::MemoryBlock decodeSetState (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    return decodeBlob (in);
}

//--- worker -> coordinator ----------------------------------------------------

inline constexpr int maxChannels = 32;

// One per enabled-bit in the attach mask.
inline constexpr int maxInputBuses = 32;

struct InputBusInfo
{
    juce::String name;
    int channels = 0;   // when enabled
    bool enabled = false;
};

// Lets the coordinator shape its proxy like the real plugin.
// Sent with the load result, before the proxy exists.
struct PluginShape
{
    std::vector<InputBusInfo> inputBuses;
    int numOutputChannels = 2;
    bool acceptsMidi = false;
    bool producesMidi = false;
    bool isInstrument = false;
};

inline juce::MemoryBlock encodeLoadResult (bool success, const juce::String& error, const juce::String& name,
                                           const juce::String& vendor, const std::vector<ParamInfo>& params,
                                           const PluginShape& shape = {})
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::loadResult));
    out.writeBool (success);
    out.writeString (error);
    out.writeString (name);
    out.writeString (vendor);
    out.writeInt (static_cast<int> (params.size()));
    for (const auto& p : params)
    {
        out.writeString (p.name);
        out.writeFloat (p.defaultValue);
    }
    out.writeInt (static_cast<int> (shape.inputBuses.size()));
    for (const auto& bus : shape.inputBuses)
    {
        out.writeString (bus.name);
        out.writeInt (bus.channels);
        out.writeBool (bus.enabled);
    }
    out.writeInt (shape.numOutputChannels);
    out.writeBool (shape.acceptsMidi);
    out.writeBool (shape.producesMidi);
    out.writeBool (shape.isInstrument);
    return mb;
}

struct LoadResult { bool success; juce::String error, name, vendor; std::vector<ParamInfo> params; PluginShape shape; };

inline LoadResult decodeLoadResult (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    LoadResult r;
    r.success = in.readBool();
    r.error = in.readString();
    r.name = in.readString();
    r.vendor = in.readString();
    // Minimum entry: a string terminator plus a float.
    const auto count = clampedWireCount (in, in.readInt(), 5);
    r.params.reserve (static_cast<size_t> (count));
    for (int i = 0; i < count; ++i)
    {
        ParamInfo p;
        p.name = in.readString();
        p.defaultValue = in.readFloat();
        r.params.push_back (p);
    }
    // Minimum entry: a string terminator, an int and a bool.
    const auto busCount = juce::jmin (maxInputBuses, clampedWireCount (in, in.readInt(), 6));
    for (int i = 0; i < busCount; ++i)
    {
        InputBusInfo bus;
        bus.name = in.readString();
        bus.channels = juce::jlimit (0, maxChannels, in.readInt());
        bus.enabled = in.readBool();
        r.shape.inputBuses.push_back (bus);
    }
    r.shape.numOutputChannels = in.readInt();
    r.shape.acceptsMidi = in.readBool();
    r.shape.producesMidi = in.readBool();
    r.shape.isInstrument = in.readBool();
    return r;
}

// Latency is only meaningful after the worker's prepareToPlay().
// Queried at attach only. No change notification.
// Input channels let the proxy catch a refused bus toggle.
inline juce::MemoryBlock encodeAttachAck (bool success, int latencySamples = 0, int numInputChannels = 0)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::attachAck));
    out.writeBool (success);
    out.writeInt (latencySamples);
    out.writeInt (numInputChannels);
    return mb;
}

struct AttachAck { bool success; int latencySamples; int numInputChannels; };

inline AttachAck decodeAttachAck (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    AttachAck r;
    r.success = in.readBool();
    r.latencySamples = in.readInt();
    r.numInputChannels = in.readInt();
    return r;
}

inline juce::MemoryBlock encodeStateResult (const juce::MemoryBlock& state)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::stateResult));
    out.writeInt (static_cast<int> (state.getSize()));
    out.write (state.getData(), state.getSize());
    return mb;
}

inline juce::MemoryBlock decodeStateResult (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    return decodeBlob (in);
}

// Returns every parameter value after setState, in LoadResult order.
// Without it, the proxy cache and knobs go stale.
inline juce::MemoryBlock encodeSetStateAck (bool success, const std::vector<float>& currentValues)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::setStateAck));
    out.writeBool (success);
    out.writeInt (static_cast<int> (currentValues.size()));
    for (auto v : currentValues)
        out.writeFloat (v);
    return mb;
}

struct SetStateAck { bool success; std::vector<float> currentValues; };

inline SetStateAck decodeSetStateAck (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    SetStateAck r;
    r.success = in.readBool();
    const auto count = clampedWireCount (in, in.readInt(), 4);
    r.currentValues.reserve (static_cast<size_t> (count));
    for (int i = 0; i < count; ++i)
        r.currentValues.push_back (in.readFloat());
    return r;
}

//==============================================================================
// Audio channel: a file both processes memory-map by path.
//
// Layout: RegionHeader | params | audio | MIDI in | MIDI out.
// Audio holds max(in, out) channels, never forced stereo.

// Per direction, per frame. Overflow events are dropped.
// Each event: 4-byte position, 2-byte length, raw bytes.
inline constexpr int midiAreaBytes = 64 * 1024;

enum class SlotState : uint32_t { empty = 0, filled = 1, processed = 2 };

// Play head at frame start, for tempo-synced plugins.
// Written before `filled`, read after it. That orders it.
struct TransportBlock
{
    enum Flags : uint32_t
    {
        valid = 1u << 0, hasBpm = 1u << 1, hasPpq = 1u << 2, hasSeconds = 1u << 3,
        hasTimeSig = 1u << 4, hasBarStart = 1u << 5, hasBarCount = 1u << 6, hasSamples = 1u << 7,
        playing = 1u << 8, recording = 1u << 9, looping = 1u << 10, hasLoop = 1u << 11
    };

    uint32_t flags = 0;
    int32_t timeSigNumerator = 4, timeSigDenominator = 4;
    double bpm = 120.0, ppq = 0.0, seconds = 0.0, ppqLastBarStart = 0.0, loopStart = 0.0, loopEnd = 0.0;
    int64_t barCount = 0, timeInSamples = 0;
};

inline TransportBlock packTransport (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position)
{
    TransportBlock t;
    if (! position.hasValue())
        return t;

    t.flags = TransportBlock::valid;
    if (const auto v = position->getBpm())                     { t.flags |= TransportBlock::hasBpm; t.bpm = *v; }
    if (const auto v = position->getPpqPosition())             { t.flags |= TransportBlock::hasPpq; t.ppq = *v; }
    if (const auto v = position->getTimeInSeconds())           { t.flags |= TransportBlock::hasSeconds; t.seconds = *v; }
    if (const auto v = position->getTimeInSamples())           { t.flags |= TransportBlock::hasSamples; t.timeInSamples = *v; }
    if (const auto v = position->getPpqPositionOfLastBarStart()) { t.flags |= TransportBlock::hasBarStart; t.ppqLastBarStart = *v; }
    if (const auto v = position->getBarCount())                { t.flags |= TransportBlock::hasBarCount; t.barCount = *v; }
    if (const auto v = position->getTimeSignature())
    {
        t.flags |= TransportBlock::hasTimeSig;
        t.timeSigNumerator = v->numerator;
        t.timeSigDenominator = v->denominator;
    }
    if (const auto v = position->getLoopPoints())
    {
        t.flags |= TransportBlock::hasLoop;
        t.loopStart = v->ppqStart;
        t.loopEnd = v->ppqEnd;
    }
    if (position->getIsPlaying())   t.flags |= TransportBlock::playing;
    if (position->getIsRecording()) t.flags |= TransportBlock::recording;
    if (position->getIsLooping())   t.flags |= TransportBlock::looping;
    return t;
}

inline juce::Optional<juce::AudioPlayHead::PositionInfo> unpackTransport (const TransportBlock& t)
{
    if ((t.flags & TransportBlock::valid) == 0)
        return {};

    juce::AudioPlayHead::PositionInfo p;
    if ((t.flags & TransportBlock::hasBpm) != 0)      p.setBpm (t.bpm);
    if ((t.flags & TransportBlock::hasPpq) != 0)      p.setPpqPosition (t.ppq);
    if ((t.flags & TransportBlock::hasSeconds) != 0)  p.setTimeInSeconds (t.seconds);
    if ((t.flags & TransportBlock::hasSamples) != 0)  p.setTimeInSamples (t.timeInSamples);
    if ((t.flags & TransportBlock::hasBarStart) != 0) p.setPpqPositionOfLastBarStart (t.ppqLastBarStart);
    if ((t.flags & TransportBlock::hasBarCount) != 0) p.setBarCount (t.barCount);
    if ((t.flags & TransportBlock::hasTimeSig) != 0)
        p.setTimeSignature (juce::AudioPlayHead::TimeSignature { t.timeSigNumerator, t.timeSigDenominator });
    if ((t.flags & TransportBlock::hasLoop) != 0)
        p.setLoopPoints (juce::AudioPlayHead::LoopPoints { t.loopStart, t.loopEnd });
    p.setIsPlaying ((t.flags & TransportBlock::playing) != 0);
    p.setIsRecording ((t.flags & TransportBlock::recording) != 0);
    p.setIsLooping ((t.flags & TransportBlock::looping) != 0);
    return p;
}

// The coordinator placement-constructs this once.
// The worker only reinterpret_casts the same bytes.
struct RegionHeader
{
    std::atomic<uint32_t> state { static_cast<uint32_t> (SlotState::empty) };
    std::atomic<int> numChannels { 0 };
    std::atomic<int> numSamples { 0 };
    int maxBlockSize = 0;   // Fixed at region creation.
    int numParams = 0;      // Fixed too.
    int channelCapacity = 0;   // Audio channels held. Fixed too.

    // 1 while the pump thread blocks on the WakeEvent.
    // The coordinator only pays SetEvent when it reads 1.
    // This flag and `filled` must both use seq_cst.
    // Store mine, then load yours, so no wake is lost.
    std::atomic<uint32_t> workerWaiting { 0 };

    // Used bytes per MIDI area.
    // Written before `filled` inbound, before `processed` outbound.
    std::atomic<int> midiInBytes { 0 };
    std::atomic<int> midiOutBytes { 0 };

    TransportBlock transport;
};

inline size_t regionSizeFor (int numParams, int maxBlockSize, int numChannels) noexcept
{
    return sizeof (RegionHeader)
         + static_cast<size_t> (juce::jmax (0, numParams)) * sizeof (std::atomic<float>)
         + static_cast<size_t> (juce::jmax (0, numChannels)) * static_cast<size_t> (maxBlockSize) * sizeof (float)
         + 2 * static_cast<size_t> (midiAreaBytes);
}

// Writes events in [0, numSamples). Returns bytes used.
// Events that don't fit are dropped.
inline int writeMidiArea (uint8_t* area, const juce::MidiBuffer& midi, int capacity = midiAreaBytes) noexcept
{
    int used = 0;
    for (const auto meta : midi)
    {
        const int need = 6 + meta.numBytes;
        if (meta.numBytes <= 0 || meta.numBytes > 0xFFFF || used + need > capacity)
            continue;

        const int32_t pos = meta.samplePosition;
        const uint16_t size = (uint16_t) meta.numBytes;
        std::memcpy (area + used, &pos, 4);
        std::memcpy (area + used + 4, &size, 2);
        std::memcpy (area + used + 6, meta.data, (size_t) meta.numBytes);
        used += need;
    }
    return used;
}

// Bounds-checks every record, since another process wrote it.
// maxSamplePosition >= 0 clamps late stamps into the frame.
inline void readMidiArea (const uint8_t* area, int bytes, juce::MidiBuffer& midi, int maxSamplePosition = -1) noexcept
{
    bytes = juce::jlimit (0, midiAreaBytes, bytes);
    int pos = 0;
    while (pos + 6 <= bytes)
    {
        int32_t samplePosition = 0;
        uint16_t size = 0;
        std::memcpy (&samplePosition, area + pos, 4);
        std::memcpy (&size, area + pos + 4, 2);

        if (size == 0 || pos + 6 + size > bytes)
            break;

        int at = juce::jmax (0, (int) samplePosition);
        if (maxSamplePosition >= 0)
            at = juce::jmin (at, maxSamplePosition);
        midi.addEvent (area + pos + 6, (int) size, at);
        pos += 6 + size;
    }
}

// View over mapped bytes. Never owns them.
//
// DESIGN NOTE: raw mapped bytes as std::atomic is technically UB.
// It works for lock-free atomics on mainstream compilers.
// The creator still placement-constructs via createNew().
class RegionView
{
public:
    RegionView (void* base, int numParamsIn, int maxBlockSizeIn, int numChannelsIn) noexcept
        : header (static_cast<RegionHeader*> (base)),
          paramsBase (reinterpret_cast<std::atomic<float>*> (static_cast<uint8_t*> (base) + sizeof (RegionHeader))),
          audioBase (reinterpret_cast<float*> (paramsBase + numParamsIn)),
          midiInBase (reinterpret_cast<uint8_t*> (audioBase + static_cast<size_t> (numChannelsIn) * static_cast<size_t> (maxBlockSizeIn))),
          midiOutBase (midiInBase + midiAreaBytes),
          numParamsCached (numParamsIn),
          maxBlockSizeCached (maxBlockSizeIn),
          numChannelsCached (numChannelsIn)
    {
    }

    // Placement-constructs header and atomics over `base`. Call once.
    // `base` needs regionSizeFor() bytes.
    static RegionView createNew (void* base, int numParams, int maxBlockSize, int numChannels) noexcept
    {
        auto* header = new (base) RegionHeader();
        header->maxBlockSize = maxBlockSize;
        header->numParams = numParams;
        header->channelCapacity = numChannels;

        auto* paramsBase = reinterpret_cast<std::atomic<float>*> (static_cast<uint8_t*> (base) + sizeof (RegionHeader));
        for (int i = 0; i < numParams; ++i)
            new (&paramsBase[i]) std::atomic<float> (0.0f);

        return RegionView (base, numParams, maxBlockSize, numChannels);
    }

    RegionHeader* header;

    [[nodiscard]] std::atomic<float>& param (int index) noexcept { return paramsBase[index]; }
    [[nodiscard]] int getNumParams() const noexcept { return numParamsCached; }
    [[nodiscard]] int getNumChannels() const noexcept { return numChannelsCached; }
    [[nodiscard]] int getMaxBlockSize() const noexcept { return maxBlockSizeCached; }
    [[nodiscard]] uint8_t* midiIn() noexcept  { return midiInBase; }
    [[nodiscard]] uint8_t* midiOut() noexcept { return midiOutBase; }

    [[nodiscard]] float* channel (int channelIndex) noexcept
    {
        return audioBase + static_cast<size_t> (channelIndex) * static_cast<size_t> (maxBlockSizeCached);
    }

private:
    std::atomic<float>* paramsBase;
    float* audioBase;
    uint8_t* midiInBase;
    uint8_t* midiOutBase;
    int numParamsCached, maxBlockSizeCached, numChannelsCached;
};

// For launchWorkerProcess. Must be short and alphanumeric.
inline const juce::String commandLineUniqueID { "loomPluginSandbox" };

} // namespace loom::sandbox
