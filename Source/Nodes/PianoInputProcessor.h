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
    A hardware MIDI controller source, backing NodeKind::PianoInput. No audio
    buses and no MIDI *input* of any kind - it is a pure MIDI generator, the
    same isMidiEffect()/producesMidi() shape as SequencerProcessor. The user
    picks a juce::MidiInput device (their piano / pad controller) on the node;
    every message that device sends - note on/off, CC, pitch-bend, aftertouch,
    program change, all of it - is forwarded, unchanged, out this node's one
    "MIDI Out" port.

    DESIGN NOTE - own juce::MidiInput, NOT the global MidiControllerHub: the
    hub (Settings > MIDI) exists solely for MIDI Learn / mapping capture and
    is a single, machine-wide, persisted-in-AppSettings choice. This node
    instead opens its OWN juce::MidiInput instance, so two Piano Input nodes
    may select the same device, different devices, or the same device the hub
    already has open - each is an independent OS handle. Reusing the hub here
    would have coupled an in-graph node to a global setting it has no reason
    to share.

    Lock-free MIDI hand-off - copies MidiControllerHub's exact pattern (see
    that class's own long DESIGN NOTE for why juce::AbstractFifo, not a
    ModulationRouter-style triple-buffer exchange, is the right primitive for
    "a queue of discrete events, none may be lost"):
      - handleIncomingMidiMessage() runs on JUCE's own dedicated MIDI thread.
        It writes one juce::MidiMessage into a fixed-capacity ring slot and
        advances one atomic index - no allocation (a <=3-byte channel-voice
        message stores inline in juce::MidiMessage, no heap - same note
        MidiControllerHub documents), no lock, no syscall, no throw. A write
        past capacity is logged and dropped rather than blocking.
      - processBlock() runs on the audio thread and is the CONSUMER (unlike
        MidiControllerHub, whose consumer is the message thread) - fine,
        juce::AbstractFifo does not care which threads its two ends run on.
        It drains every ready slot straight into the graph-provided
        juce::MidiBuffer via addEvent(..., 0), all at sample offset 0. That
        addEvent-at-a-fixed-offset call is exactly what SequencerProcessor /
        PianoRollProcessor already make in their own processBlock and is
        within this codebase's established RT budget - no allocation, no
        lock, no syscall. Emitting at sample 0 costs up to ~one block of
        timing jitter, matching every other cross-thread MIDI hand-off here.

    Device lifecycle (setDevice / closeDevice / destructor) is MESSAGE-THREAD
    ONLY, driven by ProjectController. Destroying the juce::MidiInput stops
    its callback thread first (its own destructor contract) before ringBuffer
    dies - same reasoning as MidiControllerHub::stopCurrentInput.

    DESIGN NOTE, MIDI debug pass, closing a device releases what it held:
    a key or the sustain pedal held down while the device was switched or
    closed never sent its release, so the instrument downstream rang
    forever. processBlock now tracks which notes and pedals are down, per
    channel, from what it forwards. stopCurrentInput() raises a flag, and
    the next block sends a Note Off for every held note and a pedal-up for
    every held pedal, after draining what the old device had queued.

    DESIGN NOTE, a failed switch keeps the working device: setDevice()
    opens the new device before closing the old one. If the open fails, the
    old device stays open and stays desired, matching the descriptor,
    which ProjectController leaves alone on failure. A failed open with no
    device open (a project loaded without its hardware) still records the
    identifier as desired, for the reopen on replug.

    DESIGN NOTE, Timing (per node, stepped param): Direct puts every message
    at sample 0 of the next block, the lowest latency but up to one device
    buffer of jitter, since a message's place within the buffer is lost.
    Stable stamps each message on arrival (getMillisecondCounterHiRes, on
    the MIDI thread) and places it at its own offset inside a window that
    trails real time by one device buffer: a fixed one-buffer latency, no
    jitter. The window is a running clock advanced by each pass's length, so
    the engine's sub-blocks each take their own slice of it; messages newer
    than the current slice wait in the fifo for the pass that covers them.
    The clock re-anchors if it drifts more than a few ms from real time
    (device restart, a long stall). A device close drains everything at
    once, whatever the mode, so its releases come after the last message.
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

    // Stepped, 0 = Direct, 1 = Stable. See the Timing DESIGN NOTE.
    static constexpr uint32_t timingParamId = 1;
    enum class Timing { Direct = 0, Stable = 1 };
    void setParamValue (uint32_t paramId, float value) override;

    // The descriptor's Timing param: stepped, so never a modulation target.
    // Shared by buildDescriptor and ProjectState's load-time backfill.
    [[nodiscard]] static ParamDescriptor makeTimingParam()
    {
        return { timingParamId, "Timing", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true };
    }

    // --- Device lifecycle: message-thread only, driven by ProjectController ---

    // Opens `identifier` (one of juce::MidiInput::getAvailableDevices()'s own
    // MidiDeviceInfo::identifier values), then closes whatever was open
    // before. The new input only starts after the old one is gone, so the
    // fifo never has two producers. "" means closeDevice(). Idempotent when
    // `identifier` is already open. A failed open keeps the old device; with
    // none open it records `identifier` as desired (mirrors
    // MidiControllerHub::openDevice), so refreshPianoInputDevices() can
    // reopen it once the hardware reappears. Returns false (and logs) if a
    // non-empty identifier can't be opened.
    bool setDevice (const juce::String& identifier);

    // Explicit "close, no replacement" - also forgets the desired identifier
    // (same precedent as MidiControllerHub::closeDevice).
    void closeDevice();

    // The identifier currently OPEN ("" if none) - clears the instant the
    // hardware disappears.
    [[nodiscard]] juce::String getDeviceIdentifier() const { return openDeviceIdentifier; }

    // The identifier last asked for, surviving a failed/again open and a
    // hot-unplug ("" only if nothing has ever been requested, or after an
    // explicit closeDevice()). Mirrors MidiControllerHub::getDesiredDeviceIdentifier.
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

    // juce::MidiInputCallback override - public (rather than this class's
    // private-inheritance default) purely so a test can drive it directly
    // without a real juce::MidiInput device, the same "public override for
    // testability" precedent MidiControllerHub::handleIncomingMidiMessage
    // already establishes. RT-safe - see this class's own DESIGN NOTE.
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override;

    // Tests only, before any message or block: replaces the ms clock.
    void setClockForTest (double (*clock)() noexcept) noexcept { clockMs = clock; }

private:
    // Total ring capacity; AbstractFifo reserves one slot as a full/empty
    // sentinel, so usable capacity is one less. Same value and rationale as
    // MidiControllerHub::fifoCapacity - generous relative to any realistic
    // single-controller burst between two audio blocks.
    static constexpr int fifoCapacity = 512;

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<juce::MidiMessage, fifoCapacity> ringBuffer;

    std::unique_ptr<juce::MidiInput> midiInput;
    juce::String openDeviceIdentifier;
    juce::String desiredDeviceIdentifier;

    // Set by stopCurrentInput() (message thread) after the old device's
    // callback thread has stopped; consumed by processBlock(). See the
    // "closing a device" DESIGN NOTE.
    std::atomic<bool> releaseRequested { false };

    // Audio thread only: what the forwarded stream holds down right now.
    MidiStateTracker held;

    // Arrival time of each ring slot, ms on getMillisecondCounterHiRes.
    std::array<double, fifoCapacity> ringTimeMs {};

    // The ms clock both ends stamp and place by. Tests swap it.
    double (*clockMs)() noexcept = &realClockMs;
    static double realClockMs() noexcept { return juce::Time::getMillisecondCounterHiRes(); }

    // Timing param, and the Stable window's running clock (audio thread).
    std::atomic<int> timing { (int) Timing::Direct };
    double currentSampleRate = 44100.0;
    int preparedBlockSize = 512;
    bool haveWindowClock = false;
    double windowEndMs = 0.0;

    // Forwards ready messages into `midiOut`. Stable places them inside
    // this pass's window and leaves newer ones queued, unless `drainAll`.
    void drain (juce::MidiBuffer& midiOut, int numSamples, bool stable, bool drainAll) noexcept;

    // Stops/drops the current juce::MidiInput WITHOUT forgetting
    // desiredDeviceIdentifier - shared by setDevice (about to open a
    // different identifier) and closeDevice (which additionally clears the
    // desired id). Same split as MidiControllerHub::stopCurrentInput.
    void stopCurrentInput();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PianoInputProcessor)
};

} // namespace loom
