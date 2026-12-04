#pragma once

#include <array>

namespace loom
{

/**
    The audio device's input channels, as seen from inside a graph pass.

    LoomAudioEngine copies each device callback's input into its own scratch
    buffer and publishes it here with beginCallback(); renderGraphPasses moves
    setPassOffset() along as it walks the callback in sub-blocks; endCallback()
    withdraws it. NodeKind::HardwareInput's processor (HardwareInputProcessor)
    reads its chosen channels back with getChannel().

    DESIGN NOTE - one process-wide instance, not a per-graph member: a node
    processor is built by NodeKindTraits::createProcessor with only its
    descriptor, and Loom opens exactly one audio device per process (one
    juce::AudioDeviceManager, one LoomAudioEngine attached at a time). Passing
    a bus through every factory and restore hook would touch every node kind
    for one consumer.

    DESIGN NOTE - plain fields, no atomics: the device thread writes every
    field before it calls graph.processBlock, and render workers only read
    them inside that pass. AudioWorkerPool's pass hand-off already orders the
    two (release on dispatch, acquire on pickup), the same guarantee every
    node's own buffers rely on. Outside a device callback (song export, tests
    that drive the graph directly) the bus is inactive and every read returns
    nullptr, so an export never captures a live input.
*/
class HardwareInputBus
{
public:
    // Device channels a node can address. Covers any interface JUCE hands
    // Loom in practice; channels past this are ignored.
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

    // Render threads, inside a pass. The current pass's slice of device
    // channel `channel` (0-based), or nullptr when no callback is running,
    // the channel does not exist, or the slice would run past the callback.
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
