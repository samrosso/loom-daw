#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{

/**
    Opens MIDI input hardware and queues incoming messages.
    MidiBridge::tick drains them on the message thread.
    Mappings and routing live elsewhere.

    handleIncomingMidiMessage runs on JUCE's MIDI thread.
    It must not allocate, lock or block.

    DESIGN NOTE: uses juce::AbstractFifo, not a triple buffer.
    A triple buffer keeps only the latest state.
    MIDI messages are events, and none may be lost.
*/
class MidiControllerHub final : private juce::MidiInputCallback
{
public:
    MidiControllerHub() = default;
    ~MidiControllerHub() override;

    // Message thread only. Not cached.
    [[nodiscard]] static juce::Array<juce::MidiDeviceInfo> getAvailableDevices();

    // Message thread only.
    // Remembers `identifier` even on failure, for hot plug.
    bool openDevice (const juce::String& identifier);

    // Deliberate close, so the desired device is forgotten too.
    void closeDevice();

    [[nodiscard]] bool isDeviceOpen() const noexcept { return midiInput != nullptr; }
    [[nodiscard]] juce::String getOpenDeviceIdentifier() const { return openDeviceIdentifier; }

    // Last requested device. Survives unplugs and failed opens.
    [[nodiscard]] juce::String getDesiredDeviceIdentifier() const { return desiredDeviceIdentifier; }

    // Not automatic, so tests never subscribe to the OS.
    void startWatchingForHotPlug();

    // Fires after any device change, even unrelated ones.
    using DeviceStateChangedCallback = std::function<void()>;
    void setDeviceStateChangedCallback (DeviceStateChangedCallback callback) { deviceStateChanged = std::move (callback); }

    // Pure and public, so tests need no hardware.
    enum class HotPlugAction
    {
        none,
        closeMissingDevice,
        reopenDesiredDevice
    };
    [[nodiscard]] static HotPlugAction decideHotPlugAction (bool isOpen, const juce::String& desiredIdentifier,
                                                             const juce::Array<juce::MidiDeviceInfo>& available);

    // Message thread only. Returns messages in arrival order.
    [[nodiscard]] std::vector<juce::MidiMessage> drainPendingMessages();

    // Public so tests can call it without hardware.
    // RT safe: no allocation, lock, syscall or throw.
    // SysEx is dropped because it may need the heap.
    // Clock and active sensing are dropped as unused.
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override;

private:
    // One slot is reserved, so usable capacity is 511.
    static constexpr int fifoCapacity = 512;

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<juce::MidiMessage, fifoCapacity> ringBuffer;

    // Logged by the drain, since logging can lock.
    std::atomic<int> droppedMessages { 0 };

    std::unique_ptr<juce::MidiInput> midiInput;
    juce::String openDeviceIdentifier;

    // Keeps desiredDeviceIdentifier, so hot plug can reopen it.
    void stopCurrentInput();

    // Message thread only.
    void handleDeviceListChanged();

    juce::String desiredDeviceIdentifier;
    juce::MidiDeviceListConnection deviceListConnection;
    DeviceStateChangedCallback deviceStateChanged;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiControllerHub)
};

} // namespace loom
