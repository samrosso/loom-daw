#pragma once

#include "MidiClockFollower.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace loom
{

/**
    The MIDI input an external clock arrives on, opened on its own like a
    Piano Input node's device. Keeps only the realtime messages clock
    following needs (Clock, Start, Continue, Stop, Song Position Pointer)
    and hands them to the message thread through a juce::AbstractFifo,
    the same single-producer pattern as MidiControllerHub. Remembers the
    device it was asked for and reopens it when it is plugged back in.
*/
class MidiClockInput final : private juce::MidiInputCallback
{
public:
    MidiClockInput();
    ~MidiClockInput() override;

    // Message thread. Empty closes. False when the device would not open;
    // it is still remembered and retried on the next hot-plug.
    bool open (const juce::String& identifier);
    void close();

    [[nodiscard]] bool isOpen() const noexcept { return input != nullptr; }
    [[nodiscard]] const juce::String& getDesiredIdentifier() const noexcept { return desiredIdentifier; }

    // Message thread: everything that arrived since the last call, in order.
    void drain (std::vector<MidiClockEvent>& out);

private:
    void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage&) override;
    void handleDeviceListChanged();

    static constexpr int capacity = 1024;
    juce::AbstractFifo fifo { capacity };
    std::array<MidiClockEvent, (size_t) capacity> ring {};
    std::atomic<int> dropped { 0 };

    std::unique_ptr<juce::MidiInput> input;
    juce::String desiredIdentifier;
    juce::MidiDeviceListConnection deviceListConnection;

    JUCE_DECLARE_NON_COPYABLE (MidiClockInput)
};

} // namespace loom
