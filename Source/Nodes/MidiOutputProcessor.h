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
    Hardware MIDI destination, NodeKind::MidiOutput.

    DESIGN NOTE: JUCE shares handles; see the cache patch.
    DESIGN NOTE: shared devices get no channel-wide resets.
    DESIGN NOTE: slow opens run off the message thread.
    DESIGN NOTE: audio only writes a ring; a sender thread sends.
    DESIGN NOTE: messages wait for output and graph latency.
    DESIGN NOTE: SysEx has its own ring. Offline sends nothing.
    Device lifecycle is message-thread only.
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

    // Up to three bytes and due time.
    // SysEx has size 0 and uses its own ring.
    struct Outgoing
    {
        std::array<juce::uint8, 3> bytes {};
        juce::uint8 size = 0;
        juce::uint32 sysexSize = 0;
        juce::uint32 sysexStart = 0;   // where its bytes start in the SysEx ring
        double timeMs = 0.0;
    };

    // Entry plus SysEx bytes, for tests.
    struct Drained : Outgoing
    {
        std::vector<juce::uint8> sysex;
    };

    // Sent but unreleased state, sender-owned.
    using SoundingState = MidiStateTracker;

    // `shared` means nothing channel-wide.
    [[nodiscard]] static std::vector<juce::MidiMessage> closeMessages (const SoundingState& sounding, bool shared);

    // Also ProjectState's backfill.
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

    // "" closes. Opens in the background.
    // `onDone` runs once on the message thread.
    // `superseded` means the result was dropped.
    void setDevice (const juce::String& identifier, std::function<void (OpenOutcome)> onDone = {});
    void closeDevice();

    // Hot-plug. Closes explicitly: stale handles don't recover.
    void refreshDevice (const juce::Array<juce::MidiDeviceInfo>& available);

    [[nodiscard]] juce::String getDeviceIdentifier() const { return openDeviceIdentifier; }
    [[nodiscard]] juce::String getDesiredDeviceIdentifier() const { return desiredDeviceIdentifier; }
    [[nodiscard]] bool isOpening() const noexcept { return openingIdentifier.isNotEmpty(); }

    // Message thread.
    [[nodiscard]] static int countOpenersOf (const juce::String& identifier);

    // --- Test hooks ---

    // Queues as if open, with no device.
    void enableTestCapture() noexcept { outputOpen.store (true, std::memory_order_release); }
    [[nodiscard]] std::vector<Drained> drainForTest();
    // Marks the device shared.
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

    // Fits a full panic burst without growing.
    static constexpr int fifoCapacity = 4096;
    static constexpr int scratchBytes = 32768;

    void handleTransport (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position, int numSamples,
                          bool jumped) noexcept;
    void addClockTicks (double ppq0, double beatsPerSample, int numSamples) noexcept;
    void addPanic (int sample) noexcept;
    void addChannelVoice (const juce::MidiMessage& message, int sample) noexcept;
    void push (const juce::uint8* data, int size, double timeMs) noexcept;
    // Takes SysEx bytes. Empties the ring if out of step.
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

    // Open or capturing: processBlock queues only then.
    std::atomic<bool> outputOpen { false };
    // Written by the message-thread registry.
    std::atomic<bool> deviceShared { false };

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<Outgoing, fifoCapacity> ring;
    juce::AbstractFifo sysexFifo { sysexCapacity };
    std::unique_ptr<juce::uint8[]> sysexRing;

    // --- audio thread only ---
    double currentSampleRate = 44100.0;
    double nextBlockMs = 0.0;
    bool haveBlockClock = false;
    bool wasPlaying = false;
    bool clockRunning = false;
    int64_t nextTick = 0;   // index of the next clock tick, in 1/24 beats
    PlayheadJumpDetector jumpDetector;
    juce::MidiBuffer scratch;

    // Output channel per held note; 0 = not held.
    std::array<std::array<juce::uint8, 128>, 16> outChannelFor {};
    // Channels sent Sustain On.
    std::array<bool, 16> sustainOut {};

    // --- message and sender threads ---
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
