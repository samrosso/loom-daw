#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "MidiStateTracker.h"
#include "ParameterizedNode.h"
#include "../Graph/GraphTypes.h"

#include <array>
#include <atomic>
#include <memory>

namespace loom
{

/**
    Hardware MIDI source, NodeKind::PianoInput.

    DESIGN NOTE: opens its own juce::MidiInput.
    The MIDI thread writes a FIFO; audio drains.
    Full rings drop. Device calls: message thread.

    DESIGN NOTE: closing releases notes and pedals.
    DESIGN NOTE: a failed switch keeps the device.
    DESIGN NOTE: Stable timing adds one buffer.
*/
class PianoInputProcessor final : public juce::AudioProcessor,
                                  public ParameterizedNode,
                                  private juce::MidiInputCallback
{
public:
    PianoInputProcessor();
    ~PianoInputProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiOut) override;
    using juce::AudioProcessor::processBlock;

    // 0 = Direct, 1 = Stable.
    static constexpr uint32_t timingParamId = 1;
    enum class Timing { Direct = 0, Stable = 1 };
    void setParamValue (uint32_t paramId, float value) override;

    // Shared with ProjectState's backfill.
    [[nodiscard]] static ParamDescriptor makeTimingParam()
    {
        return { timingParamId, "Timing", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }

    // --- Device lifecycle: message thread only ---

    // Opens before closing, so the fifo has one producer.
    // "" closes. Failures keep the old device,
    // or record `identifier` for replug. False on failure.
    bool setDevice (const juce::String& identifier);

    // Also forgets the desired identifier.
    void closeDevice();

    // "" once the hardware disappears.
    [[nodiscard]] juce::String getDeviceIdentifier() const { return openDeviceIdentifier; }

    // Survives failures and unplugging.
    [[nodiscard]] juce::String getDesiredDeviceIdentifier() const { return desiredDeviceIdentifier; }

    const juce::String getName() const override { return "Piano Input"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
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

    // Public so tests can drive it. RT-safe.
    // Clock and active sensing are dropped as unused.
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override;

    // Message thread. Logging can lock, so the MIDI thread counts.
    void logDroppedMessages();

    // Tests only, before any message or block.
    void setClockForTest (double (*clock)() noexcept) noexcept { clockMs = clock; }

private:
    // Usable capacity is one less.
    static constexpr int fifoCapacity = 512;

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<juce::MidiMessage, fifoCapacity> ringBuffer;
    std::atomic<int> droppedMessages { 0 };

    std::unique_ptr<juce::MidiInput> midiInput;
    juce::String openDeviceIdentifier;
    juce::String desiredDeviceIdentifier;

    // Message sets after the old callback stops.
    std::atomic<bool> releaseRequested { false };

    // Audio thread only.
    MidiStateTracker held;

    // Arrival ms per ring slot.
    std::array<double, fifoCapacity> ringTimeMs {};

    // Tests swap it.
    double (*clockMs)() noexcept = &realClockMs;
    static double realClockMs() noexcept { return juce::Time::getMillisecondCounterHiRes(); }

    // Timing param; window clock is audio-only.
    std::atomic<int> timing { (int) Timing::Direct };
    double currentSampleRate = 44100.0;
    int preparedBlockSize = 512;
    bool haveWindowClock = false;
    double windowEndMs = 0.0;

    // Stable leaves newer messages queued unless `drainAll`.
    void drain (juce::MidiBuffer& midiOut, int numSamples, bool stable, bool drainAll) noexcept;

    // Keeps desiredDeviceIdentifier.
    void stopCurrentInput();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoInputProcessor)
};

} // namespace loom
