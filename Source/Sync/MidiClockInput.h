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
    The external clock's own MIDI input.
    Passes only clock related messages, via a juce::AbstractFifo.
    Single producer, like MidiControllerHub.
    Reopens its device on replug.
*/
class MidiClockInput final : private juce::MidiInputCallback
{
public:
    MidiClockInput();
    ~MidiClockInput() override;

    // Message thread. Empty closes.
    // A failed device is retried on hot plug.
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
