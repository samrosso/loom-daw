#pragma once

#include <atomic>

namespace loom
{

/**
    Output latency of the open audio device, in seconds.
    Driver-reported, buffer included. 0 with no device.

    One process-wide value, like HardwareInputBus.
    LoomAudioEngine writes it on device start and stop.
    MidiOutputProcessor reads it to send in time.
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
