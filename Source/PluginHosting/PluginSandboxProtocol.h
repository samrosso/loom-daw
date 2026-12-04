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
    M9, §5.3/§8: the wire protocol between a SandboxedPluginNode (coordinator,
    running in the main process) and a PluginSandboxWorker (worker, running in
    its own disposable child process). Shared by both sides' .cpp files so
    they can't drift apart, same rationale as every other coordinator/worker
    pair in this project (the CLAP header the host and every fixture both
    include, the ValueTree identifiers ProjectState.cpp centralises).

    Two channels, matching §5.3's design exactly:
      - Control (this file's Message/MessageType): juce::ChildProcessCoordinator/
        Worker, one juce::MemoryBlock per call, background-thread callbacks.
        Used for the handshake (load a plugin, size and attach the shared
        audio region, request/apply full state) and for crash simulation -
        nothing here is audio-rate.
      - Audio (this file's RegionHeader/RegionView): a lock-free single-slot
        handshake in shared memory (a juce::MemoryMappedFile-backed temp
        file, mapped independently by each process - see
        SandboxedPluginNode.cpp/PluginSandboxWorker.cpp). Audio-rate,
        touched by SandboxedPluginNode::processBlock() every block.

    DESIGN NOTE: §5.3 says "a lock-free SPSC ring buffer in shared memory".
    What's actually implemented is a single-slot handshake (ringDepth == 1
    in spirit) rather than a multi-slot ring. The reason: SandboxedPluginNode
    ::processBlock() is synchronous by construction - AudioProcessorGraph's
    pull model needs *this block's* output before processBlock() returns, so
    a deeper ring would only smooth over jitter the parent isn't actually
    equipped to tolerate (it can't return early and collect the result
    later). A single slot, entered only by the producer (parent) once it has
    positively confirmed the previous occupant was already consumed - either
    by a completed wait, or by discovering on a later block that a
    previously-abandoned wait has since resolved - is provably race-free
    (see SandboxedPluginNode::processBlock's comment) and is exactly as much
    machinery as that synchronous contract can actually use. A multi-slot
    ring is the right design if a future milestone adds real look-ahead
    latency compensation (process block N, report output for block N-k); it
    would be premature complexity for what M9 asks for.
*/

//==============================================================================
// Control channel

enum class MessageType : uint32_t
{
    loadPlugin = 1,          // coordinator -> worker
    loadResult = 2,          // worker -> coordinator
    attachSharedMemory = 3,  // coordinator -> worker
    attachAck = 4,           // worker -> coordinator
    getState = 5,            // coordinator -> worker
    stateResult = 6,         // worker -> coordinator
    setState = 7,            // coordinator -> worker
    setStateAck = 8,         // worker -> coordinator
    simulateCrash = 9,       // coordinator -> worker (no reply - see PluginSandboxWorker)
};

// Peeks the message type without decoding the rest - every message starts
// with one uint32 written via writeInt, matching juce::MemoryInputStream's
// readInt(). Returns an out-of-range value (0) for a malformed/empty block
// rather than asserting - a coordinator/worker pair only ever exchanges
// messages this file produced, but §2.3 still prefers a clean failure path
// over trusting IPC input unconditionally.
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

inline juce::MemoryBlock encodeAttachSharedMemory (const juce::String& filePath, int numParams, int maxBlockSize,
                                                   int numChannels)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::attachSharedMemory));
    out.writeString (filePath);
    out.writeInt (numParams);
    out.writeInt (maxBlockSize);
    out.writeInt (numChannels);
    return mb;
}

struct AttachSharedMemoryRequest { juce::String filePath; int numParams; int maxBlockSize; int numChannels; };

inline AttachSharedMemoryRequest decodeAttachSharedMemory (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    AttachSharedMemoryRequest r;
    r.filePath = in.readString();
    r.numParams = in.readInt();
    r.maxBlockSize = in.readInt();
    r.numChannels = in.readInt();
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

// A length or count read off the wire, clamped to what the stream still
// holds. A negative or huge value from a truncated or corrupt message would
// otherwise become a multi-gigabyte allocation (bad_alloc) or a runaway loop.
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

// What the coordinator needs to shape its own proxy like the real plugin:
// main audio channel counts (an instrument has no input) and MIDI in/out.
// Sent with the load result because SandboxedPluginNode's JUCE bus layout is
// fixed at construction, which happens only after this reply arrives.
struct PluginShape
{
    int numInputChannels = 2;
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
    out.writeInt (shape.numInputChannels);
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
    // Each entry is at least a string terminator plus a float.
    const auto count = clampedWireCount (in, in.readInt(), 5);
    r.params.reserve (static_cast<size_t> (count));
    for (int i = 0; i < count; ++i)
    {
        ParamInfo p;
        p.name = in.readString();
        p.defaultValue = in.readFloat();
        r.params.push_back (p);
    }
    r.shape.numInputChannels = in.readInt();
    r.shape.numOutputChannels = in.readInt();
    r.shape.acceptsMidi = in.readBool();
    r.shape.producesMidi = in.readBool();
    r.shape.isInstrument = in.readBool();
    return r;
}

// latencySamples (latency-compensation pass): the worker's own
// plugin->getLatencySamples(), read right after the plugin->prepareToPlay()
// call handleAttachSharedMemory() already makes (see PluginSandboxWorker.cpp)
// - the earliest point in this protocol a sandboxed plugin's *real* latency
// (as opposed to whatever it reports before ever being prepared, which for
// both VST3 and CLAP is meaningless/zero) is actually known, matching how
// SandboxedPluginNode::prepareToPlay() is also the one place this project's
// sandboxed PDC support re-queries it - load-time (and reattach-time) only,
// deliberately no separate async "latency changed" notification, the same
// scope cut ClapPluginFormat.cpp's own hostGetExtension() comment documents
// for the in-process CLAP path.
inline juce::MemoryBlock encodeAttachAck (bool success, int latencySamples = 0)
{
    juce::MemoryBlock mb;
    juce::MemoryOutputStream out (mb, false);
    out.writeInt (static_cast<int> (MessageType::attachAck));
    out.writeBool (success);
    out.writeInt (latencySamples);
    return mb;
}

struct AttachAck { bool success; int latencySamples; };

inline AttachAck decodeAttachAck (const juce::MemoryBlock& mb)
{
    juce::MemoryInputStream in (mb, false);
    in.readInt();
    AttachAck r;
    r.success = in.readBool();
    r.latencySamples = in.readInt();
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

// Reported after a setState apply: the plugin's own current value for every
// parameter, in the same order LoadResult reported them - so the
// coordinator's proxy SandboxParameter cache can be resynced the same way
// M8's ClapParameter::updateFromProcessor resyncs after a CLAP state load
// (see its class comment) - without this, getValue()/the UI's macro knobs
// would keep showing whatever was cached before the state changed.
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
// Audio channel: a memory-mapped region both processes open independently by
// path (see SandboxedPluginNode::loadAndAttach / PluginSandboxWorker::
// handleAttachSharedMemory).
//
// Layout: RegionHeader | params | audio | MIDI in | MIDI out. Audio holds
// max(in, out) channels of the hosted plugin, so an instrument (no input)
// or a mono plugin is carried as it really is, not forced to stereo.

inline constexpr int maxChannels = 32;

// Bytes per direction for one frame's MIDI. Each event is a 4-byte sample
// position, a 2-byte length, then the raw bytes. 64 KiB is thousands of
// short messages per frame; past it, events are dropped, never reallocated.
inline constexpr int midiAreaBytes = 64 * 1024;

enum class SlotState : uint32_t { empty = 0, filled = 1, processed = 2 };

// The coordinator's play head at the start of the frame, flattened to plain
// data so the worker can hand it to the hosted plugin (tempo-synced plugins
// in the sandbox follow Loom's transport). Written before the `filled`
// store and read after it, so the slot handshake orders it.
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

// Plain-old-data, placement-constructed once by the coordinator (the region's
// creator) immediately after the backing file is sized - see
// SandboxedPluginNode::loadAndAttach. The worker only ever reinterpret_casts
// the same mapped bytes; it never reconstructs the atomics, since both
// processes' mappings back the same physical memory.
struct RegionHeader
{
    std::atomic<uint32_t> state { static_cast<uint32_t> (SlotState::empty) };
    std::atomic<int> numChannels { 0 };
    std::atomic<int> numSamples { 0 };
    int maxBlockSize = 0;   // fixed for the region's lifetime, set once at creation
    int numParams = 0;      // ditto
    int channelCapacity = 0;   // ditto: audio channels the region holds

    // 1 while the worker's pump thread is blocked on (or about to block on)
    // the WakeEvent, 0 while it is processing or spinning. The coordinator
    // only pays the SetEvent syscall when this reads 1. Both sides use
    // seq_cst for this flag and for the `filled` store that pairs with it
    // (store mine, then load yours), so at least one side always sees the
    // other and a wake is never lost. See SandboxWakeEvent.h.
    std::atomic<uint32_t> workerWaiting { 0 };

    // Used bytes of each MIDI area, written alongside the slot handshake:
    // coordinator -> worker before `filled`, worker -> coordinator before
    // `processed`.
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

// Writes `midi` events whose sample position lies in [0, numSamples) into a
// MIDI area. Returns the bytes used. Events that don't fit are dropped.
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

// Appends a MIDI area's events to `midi`. Bounds-checks every record, since
// the other process wrote it. `maxSamplePosition` (when >= 0) clamps late
// positions: a plugin that stamps an event at its block length would
// otherwise land past the frame and never be played out.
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

// A view over an already-mapped region's bytes - never owns the memory.
// Constructed identically by both processes once each has independently
// memory-mapped the same backing file (see regionSizeFor's call sites).
//
// DESIGN NOTE: treating a shared-memory mapping's raw (zero-filled-by-the-OS)
// bytes as already-valid std::atomic objects is undefined behaviour in the
// strict standard sense, even though it works on every mainstream platform/
// compiler for lock-free atomics of trivially-copyable types (the actual
// object representation is just the plain type, no hidden state) - the same
// judgement call most hand-rolled shared-memory IPC code makes. To avoid
// relying on that where it's easy not to, the region's *creator* (the
// coordinator - see SandboxedPluginNode::prepareToPlay) explicitly placement-
// constructs every atomic via createNew() below; the worker's own mapping of
// the same already-initialised bytes just wraps them with the plain
// constructor, since both processes' mappings back the same physical memory
// and construction only needs to happen once.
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

    // Placement-constructs the header and every param atomic over `base`
    // (which must be at least regionSizeFor(numParams, maxBlockSize, numChannels) bytes),
    // then returns a view over them exactly like the plain constructor
    // would. Called exactly once per region, by whichever process created
    // the backing file.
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

// commandLineUniqueID for juce::ChildProcessCoordinator::launchWorkerProcess /
// juce::ChildProcessWorker::initialiseFromCommandLine - must be short and
// alphanumeric (no spaces), per both methods' doc comments.
inline const juce::String commandLineUniqueID { "loomPluginSandbox" };

} // namespace loom::sandbox
