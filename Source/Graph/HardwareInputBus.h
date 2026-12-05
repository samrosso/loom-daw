#pragma once

#include <array>

namespace loom
{

/**
    Device input channels, visible inside a graph pass.
    LoomAudioEngine publishes them each device callback.

    DESIGN NOTE: process-wide, since one device exists.
    Processors only get their descriptor.

    DESIGN NOTE: no atomics. Written before processBlock.
    AudioWorkerPool's hand-off orders the worker reads.
    Outside callbacks, e.g. export, reads return nullptr.
*/
class HardwareInputBus
{
public:
    // Channels past this are ignored.
    static constexpr int maxChannels = 64;

    [[nodiscard]] static HardwareInputBus& get() noexcept
    {
        static HardwareInputBus instance;
        return instance;
    }

    // Device thread. `data` must stay valid until endCallback().
    void beginCallback (const float* const* data, int numChannelsIn, int numSamples) noexcept
    {
        numChannels = numChannelsIn < maxChannels ? numChannelsIn : maxChannels;
        for (int ch = 0; ch < numChannels; ++ch)
            channels[(size_t) ch] = data[ch];
        callbackSamples = numSamples;
        passOffset = 0;
    }

    // Device thread, before each graph pass inside the current callback.
    void setPassOffset (int offset) noexcept { passOffset = offset; }

    // Device thread.
    void endCallback() noexcept
    {
        numChannels = 0;
        callbackSamples = 0;
        passOffset = 0;
    }

    // Render threads: this pass's channel slice, 0-based.
    // nullptr if inactive, missing or out of range.
    [[nodiscard]] const float* getChannel (int channel, int numSamples) const noexcept
    {
        if (channel < 0 || channel >= numChannels || passOffset + numSamples > callbackSamples)
            return nullptr;
        const float* base = channels[(size_t) channel];
        return base != nullptr ? base + passOffset : nullptr;
    }

    [[nodiscard]] int getNumChannels() const noexcept { return numChannels; }

private:
    std::array<const float*, maxChannels> channels {};
    int numChannels = 0;
    int callbackSamples = 0;
    int passOffset = 0;
};

} // namespace loom
