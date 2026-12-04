#include "MidiOutputProcessor.h"

#include "../Graph/DeviceOutputLatency.h"

#include <cmath>
#include <cstring>
#include <algorithm>
#include <map>

namespace loom
{

namespace
{
constexpr juce::uint8 statusStart = 0xFA;
constexpr juce::uint8 statusContinue = 0xFB;
constexpr juce::uint8 statusStop = 0xFC;
constexpr juce::uint8 statusClock = 0xF8;
constexpr juce::uint8 statusSongPosition = 0xF2;
constexpr juce::uint8 statusSysexStart = 0xF0;

// Bounds the per-block tick walk. 24 ticks a beat at 999 BPM is ~400 a
// second, so even a 100 ms block holds about 40.
constexpr int maxTicksPerBlock = 256;

// How far behind real time the running block clock may fall before it is
// re-anchored. Wider than ordinary device callback jitter, so jitter alone
// never resets the spacing. See the timing DESIGN NOTE.
constexpr double maxLagMs = 20.0;

// Highest 16th a Song Position Pointer can name (14 bits).
constexpr int64_t maxSongPosition = 16383;

constexpr double ppqEpsilon = 1.0e-9;

// Message thread only: which nodes have each device open, for the sharing
// DESIGN NOTE.
std::map<juce::String, std::vector<MidiOutputProcessor*>>& openers()
{
    static std::map<juce::String, std::vector<MidiOutputProcessor*>> map;
    return map;
}
} // namespace

// The one background thread every node's device open runs on, see the
// "opening off the message thread" DESIGN NOTE. One thread, so opens of the
// same device never race each other. Shared by every live node through a
// SharedResourcePointer, so it exists only while a MIDI Output node does.
struct MidiOutputProcessor::OpenPool
{
    juce::ThreadPool pool { juce::ThreadPoolOptions{}.withNumberOfThreads (1).withThreadName ("Loom MIDI Open") };
};

// Drains the ring, holds each message until its time, sends it. Polls every
// millisecond, see the "audio thread to device" DESIGN NOTE. Allocation is
// fine here: this is an ordinary thread.
class MidiOutputProcessor::SenderThread final : public juce::Thread
{
public:
    explicit SenderThread (MidiOutputProcessor& o) : juce::Thread ("Loom MIDI Output"), owner (o) {}

    ~SenderThread() override { stopThread (2000); }

    void run() override
    {
        struct Pending
        {
            Outgoing entry;
            std::vector<juce::uint8> sysex;
        };

        std::vector<Pending> pending;
        pending.reserve (1024);
        size_t head = 0;

        while (! threadShouldExit())
        {
            auto& fifo = owner.fifo;
            const int ready = fifo.getNumReady();
            if (ready > 0)
            {
                const auto scope = fifo.read (ready);
                const auto take = [&] (int index)
                {
                    Pending p { owner.ring[(size_t) index], {} };
                    if (p.entry.sysexSize > 0)
                        p.sysex = owner.readSysexBytes (p.entry);
                    pending.push_back (std::move (p));
                };
                for (int i = 0; i < scope.blockSize1; ++i)
                    take (scope.startIndex1 + i);
                for (int i = 0; i < scope.blockSize2; ++i)
                    take (scope.startIndex2 + i);
            }

            // Head-of-line, so the order processBlock queued is the order
            // sent even when a re-anchor stepped a time backwards.
            const double now = juce::Time::getMillisecondCounterHiRes();
            while (head < pending.size() && pending[head].entry.timeMs <= now)
            {
                const auto& m = pending[head++];
                if (owner.midiOutput == nullptr)
                    continue;

                if (m.entry.sysexSize > 0)
                {
                    if (! m.sysex.empty())
                        owner.midiOutput->sendMessageNow (juce::MidiMessage (m.sysex.data(), (int) m.sysex.size()));
                }
                else
                {
                    owner.midiOutput->sendMessageNow (juce::MidiMessage (m.entry.bytes.data(), (int) m.entry.size));
                    owner.sounding.observe (m.entry.bytes.data(), (int) m.entry.size);
                }
            }

            if (head == pending.size())
            {
                pending.clear();
                head = 0;
            }

            wait (1);
        }
    }

private:
    MidiOutputProcessor& owner;
};

std::vector<juce::MidiMessage> MidiOutputProcessor::closeMessages (const SoundingState& state, bool shared)
{
    // Exact releases of what this node left held. A device nobody else has
    // open also gets the channel-wide Sustain Off and All Notes Off below,
    // which cover the pedals, so only a shared one needs them per channel.
    std::vector<juce::MidiMessage> out;
    state.forEachRelease ([&] (const juce::MidiMessage& m) { out.push_back (m); },
                          { /* pedals */ shared, /* bend */ true });

    if (! shared)
    {
        for (int ch = 1; ch <= 16; ++ch)
        {
            out.push_back (juce::MidiMessage::controllerEvent (ch, 64, 0));
            out.push_back (juce::MidiMessage::allNotesOff (ch));
        }
    }

    return out;
}

ParamDescriptor MidiOutputProcessor::makeOffsetParam()
{
    return { offsetParamId, "Offset", 0.0f, { minOffsetMs, maxOffsetMs }, true };
}

MidiOutputProcessor::MidiOutputProcessor()
    : juce::AudioProcessor (BusesProperties()),   // no audio buses, see the class comment
      sysexRing (std::make_unique<juce::uint8[]> ((size_t) sysexCapacity))
{
    scratch.ensureSize (scratchBytes);
}

MidiOutputProcessor::~MidiOutputProcessor()
{
    closeDevice();
}

void MidiOutputProcessor::prepareToPlay (double sampleRate, int)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    scratch.ensureSize (scratchBytes);
    resetRenderState();
}

void MidiOutputProcessor::resetRenderState() noexcept
{
    haveBlockClock = false;
    wasPlaying = false;
    clockRunning = false;
    nextTick = 0;
    jumpDetector.reset();
    for (auto& row : outChannelFor)
        row.fill (0);
    sustainOut.fill (false);
}

void MidiOutputProcessor::setParamValue (uint32_t paramId, float value)
{
    switch (paramId)
    {
        case channelParamId: channel.store (juce::jlimit (0, 16, (int) std::lround (value)), std::memory_order_relaxed); break;
        case clockParamId: clockEnabled.store (value >= 0.5f, std::memory_order_relaxed); break;
        case panicParamId: panicOnStop.store (value >= 0.5f, std::memory_order_relaxed); break;
        case offsetParamId: offsetMs.store (juce::jlimit (minOffsetMs, maxOffsetMs, value), std::memory_order_relaxed); break;
        default: break;
    }
}

void MidiOutputProcessor::setPlanLatency (int planLatency, int inputPathLatency) noexcept
{
    planLatencySamples.store (juce::jmax (0, planLatency), std::memory_order_relaxed);
    inputPathLatencySamples.store (juce::jmax (0, inputPathLatency), std::memory_order_relaxed);
}

double MidiOutputProcessor::compensationMs() const noexcept
{
    // See the timing DESIGN NOTE.
    const int graphAhead = juce::jmax (0, planLatencySamples.load (std::memory_order_relaxed)
                                              - inputPathLatencySamples.load (std::memory_order_relaxed));
    const double automatic = (double) graphAhead * 1000.0 / currentSampleRate + DeviceOutputLatency::get() * 1000.0;
    return juce::jmax (0.0, automatic + (double) offsetMs.load (std::memory_order_relaxed));
}

void MidiOutputProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    buffer.clear();   // no audio buses, kept for symmetry with PianoInputProcessor

    const int numSamples = buffer.getNumSamples();
    juce::Optional<juce::AudioPlayHead::PositionInfo> position;
    if (auto* head = getPlayHead())
        position = head->getPosition();
    const bool jumped = jumpDetector.update (position, numSamples);

    const bool open = outputOpen.load (std::memory_order_acquire);

    // See the SysEx DESIGN NOTE. A running clock still gets its Stop, so the
    // external gear doesn't sit waiting for ticks.
    if (isNonRealtime() || numSamples <= 0)
    {
        if (open && clockRunning)
        {
            const juce::uint8 stop = statusStop;
            push (&stop, 1, juce::Time::getMillisecondCounterHiRes());
        }
        resetRenderState();
        midi.clear();
        return;
    }

    scratch.clear();

    // Input first: the stop panic reads the held-note table these update.
    // Longer messages never become a juce::MidiMessage here, since one past
    // eight bytes allocates.
    for (const auto metadata : midi)
        if (metadata.numBytes <= 3)
            addChannelVoice (metadata.getMessage(), juce::jlimit (0, numSamples - 1, metadata.samplePosition));

    handleTransport (position, numSamples, jumped);

    const double startMs = blockStartMs (numSamples) + compensationMs();
    if (open)
    {
        const double msPerSample = 1000.0 / currentSampleRate;

        // SysEx never enters the scratch (a long one would make the
        // MidiBuffer grow on the audio thread). It is merged back in here,
        // straight from the input, at its own sample position.
        auto sysex = midi.cbegin();
        const auto sysexEnd = midi.cend();
        const auto nextSysex = [&]
        {
            while (sysex != sysexEnd && ! ((*sysex).numBytes > 3 && (*sysex).data[0] == statusSysexStart))
                ++sysex;
        };
        const auto flushSysexUpTo = [&] (int sample)
        {
            for (nextSysex(); sysex != sysexEnd; ++sysex, nextSysex())
            {
                const auto m = *sysex;
                const int at = juce::jlimit (0, numSamples - 1, m.samplePosition);
                if (at > sample)
                    break;
                pushSysex (m.data, m.numBytes, startMs + (double) at * msPerSample);
            }
        };

        for (const auto metadata : scratch)
        {
            flushSysexUpTo (metadata.samplePosition);
            push (metadata.data, metadata.numBytes, startMs + (double) metadata.samplePosition * msPerSample);
        }
        flushSysexUpTo (numSamples);
    }

    midi.clear();   // a sink: nothing leaves on the graph side
}

double MidiOutputProcessor::blockStartMs (int numSamples) noexcept
{
    // See the timing DESIGN NOTE. getMillisecondCounterHiRes reads the
    // performance counter, no kernel call; AudioWorkerPool reads it too.
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (! haveBlockClock || nextBlockMs < now - maxLagMs || nextBlockMs > now + maxLeadMs)
    {
        nextBlockMs = now;
        haveBlockClock = true;
    }

    const double start = nextBlockMs;
    nextBlockMs += (double) numSamples * 1000.0 / currentSampleRate;
    return start;
}

void MidiOutputProcessor::addChannelVoice (const juce::MidiMessage& message, int sample) noexcept
{
    const int size = message.getRawDataSize();
    if (size < 1 || size > 3)
        return;   // SysEx goes its own way, see processBlock

    juce::uint8 bytes[3] {};
    std::memcpy (bytes, message.getRawData(), (size_t) size);

    const juce::uint8 status = bytes[0];
    if (status >= 0x80 && status < 0xF0)
    {
        // See the Channel DESIGN NOTE.
        const int inChannel = status & 0x0F;
        const int type = status & 0xF0;
        const int forced = channel.load (std::memory_order_relaxed);
        int outChannel = forced > 0 ? forced : inChannel + 1;

        if (size == 3 && (type == 0x80 || type == 0x90))
        {
            const int note = bytes[1] & 0x7F;
            auto& held = outChannelFor[(size_t) inChannel][(size_t) note];
            if (type == 0x90 && bytes[2] > 0)
            {
                held = (juce::uint8) outChannel;
            }
            else
            {
                if (held != 0)
                    outChannel = held;
                held = 0;
            }
        }
        else if (size == 3 && type == 0xB0 && bytes[1] == 64)
        {
            sustainOut[(size_t) (outChannel - 1)] = bytes[2] >= 64;
        }

        bytes[0] = (juce::uint8) (type | (outChannel - 1));
    }

    scratch.addEvent (bytes, size, sample);
}

void MidiOutputProcessor::addPanic (int sample) noexcept
{
    for (size_t inChannel = 0; inChannel < outChannelFor.size(); ++inChannel)
    {
        for (size_t note = 0; note < 128; ++note)
        {
            auto& held = outChannelFor[inChannel][note];
            if (held == 0)
                continue;

            const juce::uint8 off[3] { (juce::uint8) (0x80 | (held - 1)), (juce::uint8) note, 0 };
            scratch.addEvent (off, 3, sample);
            held = 0;
        }
    }

    // See the sharing DESIGN NOTE: a shared device gets nothing channel-wide.
    const bool shared = deviceShared.load (std::memory_order_relaxed);
    for (int ch = 0; ch < 16; ++ch)
    {
        const juce::uint8 sustainOff[3] { (juce::uint8) (0xB0 | ch), 64, 0 };
        if (! shared)
        {
            const juce::uint8 allNotesOff[3] { (juce::uint8) (0xB0 | ch), 123, 0 };
            scratch.addEvent (sustainOff, 3, sample);
            scratch.addEvent (allNotesOff, 3, sample);
        }
        else if (sustainOut[(size_t) ch])
        {
            scratch.addEvent (sustainOff, 3, sample);
        }
    }
    sustainOut.fill (false);
}

void MidiOutputProcessor::handleTransport (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position,
                                           int numSamples, bool jumped) noexcept
{
    bool playing = false;
    double ppq = 0.0;
    double bpm = 120.0;
    if (position.hasValue() && position->getIsPlaying())
    {
        if (const auto ppqOpt = position->getPpqPosition(); ppqOpt.hasValue())
        {
            playing = true;
            ppq = juce::jmax (0.0, *ppqOpt);
        }
        if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
            bpm = juce::jlimit (1.0, 999.0, *bpmOpt);
    }

    if (wasPlaying && ! playing && panicOnStop.load (std::memory_order_relaxed))
        addPanic (0);
    wasPlaying = playing;

    // See the Clock DESIGN NOTE.
    const bool shouldClock = playing && clockEnabled.load (std::memory_order_relaxed)
                             && outputOpen.load (std::memory_order_relaxed);
    if (! shouldClock)
    {
        if (clockRunning)
            scratch.addEvent (&statusStop, 1, 0);
        clockRunning = false;
        return;
    }

    if (! clockRunning || jumped)
    {
        if (clockRunning)
            scratch.addEvent (&statusStop, 1, 0);

        if (ppq < ppqEpsilon)
        {
            scratch.addEvent (&statusStart, 1, 0);
            nextTick = 0;
        }
        else
        {
            // The 16th about to come, so the first tick lands on time.
            const auto sixteenth = juce::jmin (maxSongPosition, (int64_t) std::ceil (ppq * 4.0 - ppqEpsilon));
            const juce::uint8 pointer[3] { statusSongPosition, (juce::uint8) (sixteenth & 0x7F),
                                           (juce::uint8) ((sixteenth >> 7) & 0x7F) };
            scratch.addEvent (pointer, 3, 0);
            scratch.addEvent (&statusContinue, 1, 0);
            nextTick = sixteenth * (clocksPerBeat / 4);
        }
        clockRunning = true;
    }

    addClockTicks (ppq, (bpm / 60.0) / currentSampleRate, numSamples);
}

void MidiOutputProcessor::addClockTicks (double ppq0, double beatsPerSample, int numSamples) noexcept
{
    // A play head that moved back or stalled without a jump would otherwise
    // replay a burst of old ticks.
    const auto firstDue = (int64_t) std::ceil (ppq0 * clocksPerBeat - ppqEpsilon);
    if (nextTick < firstDue - 1)
        nextTick = firstDue;

    const double endPpq = ppq0 + (double) numSamples * beatsPerSample;
    for (int guard = 0; guard < maxTicksPerBlock; ++guard)
    {
        const double tickPpq = (double) nextTick / clocksPerBeat;
        if (tickPpq >= endPpq - ppqEpsilon)
            break;

        const int sample = tickPpq <= ppq0 ? 0
                                           : juce::jlimit (0, numSamples - 1,
                                                           (int) std::lround ((tickPpq - ppq0) / beatsPerSample));
        scratch.addEvent (&statusClock, 1, sample);
        ++nextTick;
    }
}

void MidiOutputProcessor::push (const juce::uint8* data, int size, double timeMs) noexcept
{
    if (size < 1 || size > 3)
        return;

    const auto scope = fifo.write (1);
    if (scope.blockSize1 <= 0)
        return;   // ring full: dropped, see the class comment

    auto& slot = ring[(size_t) scope.startIndex1];
    slot.bytes = {};
    std::memcpy (slot.bytes.data(), data, (size_t) size);
    slot.size = (juce::uint8) size;
    slot.sysexSize = 0;
    slot.timeMs = timeMs;
}

void MidiOutputProcessor::pushSysex (const juce::uint8* data, int size, double timeMs) noexcept
{
    // Both rings must have room, or neither is written: the reader takes a
    // header's bytes from the SysEx ring as it reads the header.
    if (size <= 0 || size > sysexFifo.getFreeSpace() || fifo.getFreeSpace() < 1)
        return;

    juce::uint32 start = 0;
    {
        const auto bytes = sysexFifo.write (size);
        start = (juce::uint32) bytes.startIndex1;
        if (bytes.blockSize1 > 0)
            std::memcpy (sysexRing.get() + bytes.startIndex1, data, (size_t) bytes.blockSize1);
        if (bytes.blockSize2 > 0)
            std::memcpy (sysexRing.get() + bytes.startIndex2, data + bytes.blockSize1, (size_t) bytes.blockSize2);
    }

    const auto scope = fifo.write (1);
    if (scope.blockSize1 <= 0)
        return;   // cannot happen: room was checked above, and this is the only writer

    auto& slot = ring[(size_t) scope.startIndex1];
    slot.bytes = {};
    slot.size = 0;
    slot.sysexSize = (juce::uint32) size;
    slot.sysexStart = start;
    slot.timeMs = timeMs;
}

std::vector<juce::uint8> MidiOutputProcessor::readSysexBytes (const Outgoing& entry)
{
    const int size = (int) entry.sysexSize;
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    sysexFifo.prepareToRead (size, start1, size1, start2, size2);
    if (size1 + size2 != size || (juce::uint32) start1 != entry.sysexStart)
    {
        sysexFifo.finishedRead (sysexFifo.getNumReady());   // out of step: resync, drop this one
        return {};
    }

    std::vector<juce::uint8> out ((size_t) size);
    const auto scope = sysexFifo.read (size);
    if (scope.blockSize1 > 0)
        std::memcpy (out.data(), sysexRing.get() + scope.startIndex1, (size_t) scope.blockSize1);
    if (scope.blockSize2 > 0)
        std::memcpy (out.data() + scope.blockSize1, sysexRing.get() + scope.startIndex2, (size_t) scope.blockSize2);
    return out;
}

std::vector<MidiOutputProcessor::Drained> MidiOutputProcessor::drainForTest()
{
    std::vector<Drained> out;
    const auto scope = fifo.read (fifo.getNumReady());
    const auto take = [&] (int index)
    {
        Drained d;
        static_cast<Outgoing&> (d) = ring[(size_t) index];
        if (d.sysexSize > 0)
            d.sysex = readSysexBytes (d);
        out.push_back (std::move (d));
    };
    for (int i = 0; i < scope.blockSize1; ++i)
        take (scope.startIndex1 + i);
    for (int i = 0; i < scope.blockSize2; ++i)
        take (scope.startIndex2 + i);
    return out;
}

int MidiOutputProcessor::countOpenersOf (const juce::String& identifier)
{
    const auto it = openers().find (identifier);
    return it == openers().end() ? 0 : (int) it->second.size();
}

void MidiOutputProcessor::setDevice (const juce::String& identifier, std::function<void (OpenOutcome)> onDone)
{
    // Recorded even when the open fails, so ProjectController::
    // refreshMidiOutputDevices() can open it once the hardware appears.
    desiredDeviceIdentifier = identifier;

    if (identifier.isEmpty())
    {
        closeDevice();
        if (onDone)
            onDone (OpenOutcome::opened);
        return;
    }

    if (openDeviceIdentifier == identifier && midiOutput != nullptr)
    {
        if (onDone)
            onDone (OpenOutcome::opened);   // already open: idempotent
        return;
    }

    stopCurrentOutput();   // also supersedes an open in flight

    auto open = juce::MidiOutput::prepareOpenDevice (identifier);
    if (! open)
    {
        juce::Logger::writeToLog ("MidiOutputProcessor: unknown MIDI output device " + identifier);
        if (onDone)
            onDone (OpenOutcome::failed);   // keep desiredDeviceIdentifier for a later reopen
        return;
    }

    openingIdentifier = identifier;
    const auto generation = ++openGeneration;
    std::weak_ptr<int> alive = lifeToken;

    // callAsync needs a copyable function, hence the shared holder. A
    // dropped result closes its device wherever the holder dies: on the
    // message thread, or on the job thread if no message loop is left.
    struct Opened { std::unique_ptr<juce::MidiOutput> output; };

    openPool->pool.addJob ([this, open = std::move (open), alive, generation, identifier, onDone = std::move (onDone)]
    {
        auto opened = std::make_shared<Opened>();
        opened->output = open();

        juce::MessageManager::callAsync ([this, opened, alive, generation, identifier, onDone]
        {
            // A dead node or a newer setDevice()/close: drop the result.
            // `this` is touched only after the liveness check.
            if (alive.expired() || generation != openGeneration)
            {
                if (onDone)
                    onDone (OpenOutcome::superseded);
                return;
            }

            openingIdentifier.clear();
            if (opened->output == nullptr)
            {
                juce::Logger::writeToLog ("MidiOutputProcessor: failed to open MIDI output device " + identifier);
                if (onDone)
                    onDone (OpenOutcome::failed);
                return;
            }

            installOutput (std::move (opened->output), identifier);
            if (onDone)
                onDone (OpenOutcome::opened);
        });
    });
}

void MidiOutputProcessor::installOutput (std::unique_ptr<juce::MidiOutput> output, const juce::String& identifier)
{
    midiOutput = std::move (output);

    // Anything queued before this device is stale. The sender is stopped,
    // so the message thread is the rings' only reader here.
    fifo.read (fifo.getNumReady());
    sysexFifo.read (sysexFifo.getNumReady());
    sounding.reset();

    openDeviceIdentifier = identifier;
    auto& list = openers()[identifier];
    list.push_back (this);
    for (auto* p : list)
        p->deviceShared.store (list.size() > 1, std::memory_order_relaxed);

    sender = std::make_unique<SenderThread> (*this);
    sender->startThread (juce::Thread::Priority::high);
    outputOpen.store (true, std::memory_order_release);
    juce::Logger::writeToLog ("MidiOutputProcessor: opened MIDI output device \"" + midiOutput->getName() + "\"");
}

void MidiOutputProcessor::refreshDevice (const juce::Array<juce::MidiDeviceInfo>& available)
{
    if (desiredDeviceIdentifier.isEmpty())
        return;

    bool present = false;
    for (const auto& info : available)
        present = present || info.identifier == desiredDeviceIdentifier;

    if (! present)
    {
        if (midiOutput != nullptr || isOpening())
        {
            juce::Logger::writeToLog ("MidiOutputProcessor: device " + desiredDeviceIdentifier + " went away");
            stopCurrentOutput();   // keeps desiredDeviceIdentifier
        }
    }
    else if (midiOutput == nullptr && ! isOpening())
    {
        setDevice (desiredDeviceIdentifier);
    }
}

void MidiOutputProcessor::closeDevice()
{
    stopCurrentOutput();
    desiredDeviceIdentifier.clear();
}

void MidiOutputProcessor::stopCurrentOutput()
{
    ++openGeneration;   // an open still in flight lands as stale
    openingIdentifier.clear();

    outputOpen.store (false, std::memory_order_release);
    sender.reset();   // joins the thread before the device goes away

    if (midiOutput != nullptr)
    {
        auto& map = openers();
        bool shared = false;
        if (const auto it = map.find (openDeviceIdentifier); it != map.end())
        {
            auto& list = it->second;
            list.erase (std::remove (list.begin(), list.end(), this), list.end());
            shared = ! list.empty();
            for (auto* p : list)
                p->deviceShared.store (list.size() > 1, std::memory_order_relaxed);
            if (list.empty())
                map.erase (it);
        }

        for (const auto& m : closeMessages (sounding, shared))
            midiOutput->sendMessageNow (m);
        midiOutput.reset();
    }

    sounding.reset();
    deviceShared.store (false, std::memory_order_relaxed);
    openDeviceIdentifier.clear();
}

} // namespace loom
