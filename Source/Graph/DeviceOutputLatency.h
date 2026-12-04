#pragma once

#include <atomic>

namespace loom
{

/**
    How late the open audio device plays what the graph just rendered, in
    seconds: the driver's reported output latency, which JUCE's WASAPI and
    ASIO backends already count the buffer into. 0 while no device runs.

    One process-wide value, the HardwareInputBus precedent: Loom opens one
    audio device per process and a node processor is built from its
    descriptor alone. LoomAudioEngine writes it on device start and stop;
    MidiOutputProcessor reads it per block to send in step with the audio.
*/
class DeviceOutputLatency
{
public:
    static void set (double seconds) noexcept { value().store (seconds > 0.0 ? seconds : 0.0, std::memory_order_relaxed); }
    [[nodiscard]] static double get() noexcept { return value().load (std::memory_order_relaxed); }

private:
    static std::atomic<double>& value() noexcept
    {
        static std::atomic<double> seconds { 0.0 };
        return seconds;
    }
};

} // namespace loom
