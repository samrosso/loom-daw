#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/Render/LatencyAlignedSink.h"
#include "MidiStateTracker.h"
#include "ParameterizedNode.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{

/**
    A hardware MIDI destination, backing NodeKind::MidiOutput. The mirror of
    PianoInputProcessor: one MIDI In port, no outputs, no audio buses. Every
    message arriving on MIDI In is sent to a juce::MidiOutput device the user
    picks on the node. Four params:
      - Channel: 0 keeps each message's own channel, 1..16 forces every
        channel-voice message onto that channel.
      - Clock: sends MIDI beat clock (24 per quarter note) plus Start, Stop,
        Continue and Song Position Pointer, following Loom's transport.
      - Panic on Stop: on a transport stop, sends a Note Off for every note
        this node left sounding, then All Notes Off and Sustain Off on all 16
        channels (see the sharing DESIGN NOTE for a shared device).
      - Offset: a manual trim in ms on top of the automatic latency
        compensation, see the timing DESIGN NOTE.

    DESIGN NOTE, own juce::MidiOutput per node, same as PianoInputProcessor
    opens its own juce::MidiInput: two nodes may share a device or not.
    WinMM outputs are exclusive; JUCE's Windows backend shares one OS handle
    between opens of the same device through its DeviceCache. Stock JUCE 9
    broke that cache after a device's first close (a second open then failed
    as MMSYSERR_ALLOCATED after 400 ms of retries), hence
    ThirdParty/patches/juce-midi-device-cache.patch.

    DESIGN NOTE, sharing a device. A message-thread registry counts the nodes
    that have each device open. While a device is shared, this node never
    sends a channel-wide All Notes Off or Sustain Off, since those would cut
    the other node's notes too: a stop panic and a close send only Note Offs
    for this node's own notes, plus Sustain Off on the channels this node
    itself held the pedal on. The last node to close a device also sends the
    full channel-wide reset. The sender thread counts what it actually sent,
    so a close knows this node's sounding notes exactly.

    DESIGN NOTE, opening off the message thread. Opening can take a few
    hundred ms (0.24 to 0.9 s for the Microsoft GS Wavetable Synth), so
    setDevice() resolves the id on the message thread (JUCE's device list is
    message-thread only) and runs the slow WinMM open on a background thread
    through juce::MidiOutput::prepareOpenDevice
    (ThirdParty/patches/juce-midi-output-async-open.patch). The result comes
    back on the message thread through MessageManager::callAsync. A newer
    setDevice() or a close supersedes an open still in flight: its result is
    dropped when it lands.

    DESIGN NOTE, audio thread to device. Sending is a syscall and juce::
    MidiOutput's own background queue locks and allocates, so processBlock
    never touches the device. It writes each outgoing message's bytes and a
    target time into a juce::AbstractFifo ring (the MidiControllerHub
    pattern, conventions.md), and a dedicated sender thread drains the ring,
    holds each message until its time, then calls sendMessageNow. The sender
    polls every millisecond rather than waiting on an event, because
    signalling an event from the audio thread is a syscall. A full ring drops
    the message.

    DESIGN NOTE, timing. A message's time is the block's start time plus its
    sample offset, so clock ticks keep their spacing inside a block instead
    of bunching at block starts. The block start time is a running estimate
    advanced by each block's length, re-anchored to the high resolution
    clock whenever it falls behind real time or runs more than
    maxLeadMs ahead (a dropout, a device restart). Loom renders several
    sub-blocks per device callback back to back, and the running estimate is
    what spreads them out again. Every message then waits for the audio it
    belongs with: the device's output latency (DeviceOutputLatency) plus the
    graph latency still ahead of this node (render::LatencyAlignedSink: the
    plan's total minus this node's own input path). Offset adds to that,
    and the total never goes below zero, since a message cannot leave
    before it is rendered.

    DESIGN NOTE, SysEx. A SysEx message (F0 .. F7) rides its own byte ring,
    sysexCapacity bytes, with its header in the main ring, so it keeps its
    place in the send order. One that does not fit in the free space is
    dropped. Other messages longer than three bytes (meta events) are never
    sent. Nothing is sent while the graph renders offline (isNonRealtime():
    song export, freeze), so an export never plays the external gear.

    Device lifecycle (setDevice / closeDevice / destructor) is MESSAGE-THREAD
    ONLY, driven by ProjectController, exactly like PianoInputProcessor's.
    Closing a device stops the sender thread first, then sends the reset the
    sharing DESIGN NOTE describes, so swapping devices or deleting the node
    never leaves the old device hanging.
*/
class MidiOutputProcessor final : public juce::AudioProcessor,
                                  public ParameterizedNode,
                                  public render::LatencyAlignedSink
{
public:
    static constexpr uint32_t midiInPortId = 1;

    static constexpr uint32_t channelParamId = 1;
    static constexpr uint32_t clockParamId = 2;
    static constexpr uint32_t panicParamId = 3;
    static constexpr uint32_t offsetParamId = 4;

    static constexpr float minOffsetMs = -100.0f;
    static constexpr float maxOffsetMs = 100.0f;

    static constexpr int clocksPerBeat = 24;
    static constexpr double maxLeadMs = 250.0;
    static constexpr int sysexCapacity = 65536;

    // One outgoing message: up to three bytes and the time it is due, in
    // juce::Time::getMillisecondCounterHiRes() units. A SysEx entry has
    // size 0 and its sysexSize bytes waiting in the SysEx ring.
    struct Outgoing
    {
        std::array<juce::uint8, 3> bytes {};
        juce::uint8 size = 0;
        juce::uint32 sysexSize = 0;
        juce::uint32 sysexStart = 0;   // where its bytes start in the SysEx ring
        double timeMs = 0.0;
    };

    // drainForTest()'s view: the entry plus its SysEx bytes, if any.
    struct Drained : Outgoing
    {
        std::vector<juce::uint8> sysex;
    };

    // Notes, pedals and bend this node has sent and not yet released. The
    // sender thread's record, see the sharing DESIGN NOTE.
    using SoundingState = MidiStateTracker;

    // The messages a close sends. `shared`: another node still has the
    // device open, so nothing channel-wide.
    [[nodiscard]] static std::vector<juce::MidiMessage> closeMessages (const SoundingState& sounding, bool shared);

    // The ParamDescriptor added after the first three, also ProjectState's
    // backfill for older projects.
    [[nodiscard]] static ParamDescriptor makeOffsetParam();

    MidiOutputProcessor();
    ~MidiOutputProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // render::LatencyAlignedSink. Message thread, at plan build.
    void setPlanLatency (int planLatencySamples, int inputPathLatencySamples) noexcept override;

    // --- Device lifecycle: message-thread only, driven by ProjectController ---

    enum class OpenOutcome { opened, failed, superseded };

    // "" closes. Otherwise the id is remembered as desired, even when the
    // open fails, and opened in the background (see the DESIGN NOTE).
    // `onDone` runs exactly once, on the message thread: at once when the id
    // is "", already open or unknown, otherwise when the open lands.
    // `superseded` means a newer setDevice(), a close or this node's
    // deletion came first and the result was dropped. A failed open is
    // logged.
    void setDevice (const juce::String& identifier, std::function<void (OpenOutcome)> onDone = {});
    void closeDevice();

    // Hot-plug. Closes the open device when its id left `available`
    // (keeping it desired), opens the desired id when it is back. A stale
    // OS handle to a replugged device does not recover, hence the explicit
    // close rather than PianoInput's idempotent setDevice.
    void refreshDevice (const juce::Array<juce::MidiDeviceInfo>& available);

    [[nodiscard]] juce::String getDeviceIdentifier() const { return openDeviceIdentifier; }
    [[nodiscard]] juce::String getDesiredDeviceIdentifier() const { return desiredDeviceIdentifier; }
    [[nodiscard]] bool isOpening() const noexcept { return openingIdentifier.isNotEmpty(); }

    // How many nodes have `identifier` open right now. Message thread.
    [[nodiscard]] static int countOpenersOf (const juce::String& identifier);

    // --- Test hooks ----------------------------------------------------------

    // Makes processBlock queue output as if a device were open, with no
    // device and no sender thread. drainForTest() is then the ring's reader.
    void enableTestCapture() noexcept { outputOpen.store (true, std::memory_order_release); }
    [[nodiscard]] std::vector<Drained> drainForTest();
    // Marks this node's device as shared, as the registry would.
    void setSharedForTest (bool shared) noexcept { deviceShared.store (shared, std::memory_order_relaxed); }

    const juce::String getName() const override { return "MIDI Output"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return true; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    class SenderThread;
    struct OpenPool;

    // Room for a dense block plus a full panic burst. The worst panic is
    // every note held on every channel: 2048 Offs plus 32 CCs, about 19 KB
    // of MidiBuffer at 9 bytes an event, so the scratch never grows on the
    // audio thread for it.
    static constexpr int fifoCapacity = 4096;
    static constexpr int scratchBytes = 32768;

    void handleTransport (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position, int numSamples,
                          bool jumped) noexcept;
    void addClockTicks (double ppq0, double beatsPerSample, int numSamples) noexcept;
    void addPanic (int sample) noexcept;
    void addChannelVoice (const juce::MidiMessage& message, int sample) noexcept;
    void push (const juce::uint8* data, int size, double timeMs) noexcept;
    // Sender thread (or a test's drain): takes the entry's bytes off the
    // SysEx ring. Empty, with the ring emptied, if they are not where the
    // entry says: a reopen drained the ring between a block's bytes and its
    // header, and the rings are back in step from here.
    [[nodiscard]] std::vector<juce::uint8> readSysexBytes (const Outgoing& entry);
    void pushSysex (const juce::uint8* data, int size, double timeMs) noexcept;
    [[nodiscard]] double blockStartMs (int numSamples) noexcept;
    [[nodiscard]] double compensationMs() const noexcept;
    void resetRenderState() noexcept;

    std::atomic<int> channel { 0 };
    std::atomic<bool> clockEnabled { false };
    std::atomic<bool> panicOnStop { true };
    std::atomic<float> offsetMs { 0.0f };
    std::atomic<int> planLatencySamples { 0 };
    std::atomic<int> inputPathLatencySamples { 0 };

    // True while a device is open (or test capture is on): processBlock
    // only queues output then.
    std::atomic<bool> outputOpen { false };
    // True while another node has the same device open, see the sharing
    // DESIGN NOTE. Written by the message thread's registry.
    std::atomic<bool> deviceShared { false };

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<Outgoing, fifoCapacity> ring;
    juce::AbstractFifo sysexFifo { sysexCapacity };
    std::unique_ptr<juce::uint8[]> sysexRing;

    // --- audio thread only ----------------------------------------------
    double currentSampleRate = 44100.0;
    double nextBlockMs = 0.0;
    bool haveBlockClock = false;
    bool wasPlaying = false;
    bool clockRunning = false;
    int64_t nextTick = 0;   // index of the next clock tick, in 1/24 beats
    PlayheadJumpDetector jumpDetector;
    juce::MidiBuffer scratch;

    // Out channel (1..16) each held note went out on, by input channel and
    // note; 0 = not held.
    std::array<std::array<juce::uint8, 128>, 16> outChannelFor {};
    // Out channels (0..15) this node sent Sustain On to, last it knew.
    std::array<bool, 16> sustainOut {};

    // --- message thread / sender thread -------------------------------------
    std::unique_ptr<juce::MidiOutput> midiOutput;
    std::unique_ptr<SenderThread> sender;
    SoundingState sounding;   // the sender's while it runs, the message thread's once joined
    juce::String openDeviceIdentifier;
    juce::String desiredDeviceIdentifier;
    juce::String openingIdentifier;   // an open in flight, "" when none
    uint64_t openGeneration = 0;
    std::shared_ptr<int> lifeToken = std::make_shared<int> (0);   // callAsync's proof this node still exists
    juce::SharedResourcePointer<OpenPool> openPool;

    void installOutput (std::unique_ptr<juce::MidiOutput> output, const juce::String& identifier);
    void stopCurrentOutput();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiOutputProcessor)
};

} // namespace loom
