#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    Held notes, pedals and bend per channel, plus their releases.

    DESIGN NOTE: one shared version, used by four places.
    One writer. Relaxed atomics allow later cross-thread reads.
    Never allocates.
*/
class MidiStateTracker
{
public:
    static constexpr int numChannels = 16;

    // Non-channel messages are ignored.
    void observe (const juce::uint8* data, int size) noexcept
    {
        if (data == nullptr || size < 2 || data[0] < 0x80 || data[0] >= 0xF0)
            return;

        const int ch = data[0] & 0x0F;
        const int type = data[0] & 0xF0;

        if ((type == 0x90 || type == 0x80) && size >= 3)
        {
            auto& count = notes[(size_t) (ch * 128 + (data[1] & 0x7F))];
            const auto c = count.load (std::memory_order_relaxed);
            if (type == 0x90 && data[2] != 0)
                count.store (c < 255 ? (std::uint8_t) (c + 1) : c, std::memory_order_relaxed);
            else if (c > 0)
                count.store ((std::uint8_t) (c - 1), std::memory_order_relaxed);
            return;
        }

        if (type == 0xE0 && size >= 3)
        {
            setBit (bent, ch, ((int) data[1] | ((int) data[2] << 7)) != 8192);
            return;
        }

        if (type != 0xB0 || size < 3)
            return;

        const int cc = data[1];
        const bool down = data[2] >= 64;
        if (cc == 64)
            setBit (sustain, ch, down);
        else if (cc == 66)
            setBit (sostenuto, ch, down);
        else if (cc == 121)   // Reset All Controllers lifts the pedals and centres the bend
        {
            setBit (sustain, ch, false);
            setBit (sostenuto, ch, false);
            setBit (bent, ch, false);
        }
        else if (cc == 120 || cc == 123)   // All Sound Off / All Notes Off
        {
            for (int pitch = 0; pitch < 128; ++pitch)
                notes[(size_t) (ch * 128 + pitch)].store (0, std::memory_order_relaxed);
        }
    }

    void observe (const juce::MidiMessage& message) noexcept
    {
        observe (message.getRawData(), message.getRawDataSize());
    }

    void reset() noexcept
    {
        for (auto& n : notes)
            n.store (0, std::memory_order_relaxed);
        sustain.store (0, std::memory_order_relaxed);
        sostenuto.store (0, std::memory_order_relaxed);
        bent.store (0, std::memory_order_relaxed);
    }

    // `channelIndex` is 0..15.
    [[nodiscard]] int heldCount (int channelIndex, int pitch) const noexcept
    {
        return notes[(size_t) (channelIndex * 128 + pitch)].load (std::memory_order_relaxed);
    }
    [[nodiscard]] bool isSustainDown (int channelIndex) const noexcept { return getBit (sustain, channelIndex); }
    [[nodiscard]] bool isSostenutoDown (int channelIndex) const noexcept { return getBit (sostenuto, channelIndex); }
    [[nodiscard]] bool isBent (int channelIndex) const noexcept { return getBit (bent, channelIndex); }

    struct ReleaseOptions
    {
        bool pedals = true;   // Sustain/Sostenuto Off where down
        bool bend = true;     // a centred bend where bent
    };

    // Emits every release, channel by channel.
    template <typename Emit>
    void forEachRelease (Emit&& emit, ReleaseOptions options = {}) const
    {
        for (int ch = 0; ch < numChannels; ++ch)
        {
            for (int pitch = 0; pitch < 128; ++pitch)
                for (int i = heldCount (ch, pitch); --i >= 0;)
                    emit (juce::MidiMessage::noteOff (ch + 1, pitch));

            if (options.pedals && isSustainDown (ch))
                emit (juce::MidiMessage::controllerEvent (ch + 1, 64, 0));
            if (options.pedals && isSostenutoDown (ch))
                emit (juce::MidiMessage::controllerEvent (ch + 1, 66, 0));
            if (options.bend && isBent (ch))
                emit (juce::MidiMessage::pitchWheel (ch + 1, 8192));
        }
    }

    // Audio-safe if `out` has room.
    void appendReleases (juce::MidiBuffer& out, int sample, ReleaseOptions options = {}) const noexcept
    {
        forEachRelease ([&] (const juce::MidiMessage& m) { out.addEvent (m, sample); }, options);
    }

private:
    std::array<std::atomic<std::uint8_t>, numChannels * 128> notes {};
    std::atomic<std::uint16_t> sustain { 0 }, sostenuto { 0 }, bent { 0 };

    static void setBit (std::atomic<std::uint16_t>& bits, int ch, bool on) noexcept
    {
        const auto mask = (std::uint16_t) (1u << ch);
        const auto old = bits.load (std::memory_order_relaxed);
        bits.store (on ? (std::uint16_t) (old | mask) : (std::uint16_t) (old & ~mask), std::memory_order_relaxed);
    }

    static bool getBit (const std::atomic<std::uint16_t>& bits, int ch) noexcept
    {
        return (bits.load (std::memory_order_relaxed) & (1u << ch)) != 0;
    }
};

} // namespace loom
