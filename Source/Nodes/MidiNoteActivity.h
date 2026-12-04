#pragma once

#include "NodeDisplayTypes.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    The recent Note Ons a MIDI effect node shows as live markers: MIDI
    Transpose's keyboard (ui/src/nodes/MidiTransposeNode.tsx) and MIDI
    Velocity's transfer curve (MidiVelocityNode.tsx). Each entry is the
    incoming note and velocity plus what the node sent out for it.

    DESIGN NOTE: no existing push carried this. An edge's MIDI tap
    (LevelTapProcessor) keeps one note per block and a decaying level, not
    the velocity, and pairs nothing: the input and output edges are tapped
    separately and either may be unwired. So the processor records each Note
    On itself. One writer (the audio thread) packs an event into a single
    32-bit atomic and bumps a 64-bit counter; one reader (the message
    thread's ~30Hz poll) takes everything new since its last read, newest
    `capacity` at most. Nothing allocates or locks. A reader lapped mid-read
    by a burst re-checks the counter afterwards and drops the slots the
    writer may have reused, so it never shows a half-overwritten event.
*/
class MidiNoteActivityRing
{
public:
    static constexpr int capacity = kMidiNoteActivityEvents;

    // Audio thread only (one writer). Values are 0..127.
    void record (int inNote, int inVelocity, int outNote, int outVelocity) noexcept
    {
        const uint64_t index = written.load (std::memory_order_relaxed);
        slots[(size_t) (index % (uint64_t) capacity)].store (pack (inNote, inVelocity, outNote, outVelocity),
                                                             std::memory_order_relaxed);
        written.store (index + 1, std::memory_order_release);
    }

    // Message thread only (one reader): the Note Ons recorded since the
    // previous call, oldest first, at most `capacity` of them.
    [[nodiscard]] MidiNoteActivityState read() noexcept
    {
        MidiNoteActivityState state;
        const uint64_t end = written.load (std::memory_order_acquire);
        const uint64_t from = std::max (readCount, end > (uint64_t) capacity ? end - (uint64_t) capacity : uint64_t { 0 });

        std::array<uint32_t, (size_t) capacity> packed {};
        for (uint64_t i = from; i < end; ++i)
            packed[(size_t) (i - from)] = slots[(size_t) (i % (uint64_t) capacity)].load (std::memory_order_relaxed);

        // Slots below `firstIntact` may have been rewritten while we read.
        std::atomic_thread_fence (std::memory_order_acquire);
        const uint64_t after = written.load (std::memory_order_relaxed);
        const uint64_t firstIntact = after > (uint64_t) capacity ? after - (uint64_t) capacity : 0;

        for (uint64_t i = std::max (from, firstIntact); i < end; ++i)
            state.events[(size_t) state.eventCount++] = unpack (packed[(size_t) (i - from)]);

        state.eventsTotal = end;
        readCount = end;
        return state;
    }

private:
    static uint32_t pack (int inNote, int inVelocity, int outNote, int outVelocity) noexcept
    {
        const auto b = [] (int v) { return (uint32_t) std::clamp (v, 0, 127); };
        return b (inNote) | (b (inVelocity) << 7) | (b (outNote) << 14) | (b (outVelocity) << 21);
    }

    static MidiNoteActivityEvent unpack (uint32_t p) noexcept
    {
        return { (uint8_t) (p & 127u), (uint8_t) ((p >> 7) & 127u), (uint8_t) ((p >> 14) & 127u), (uint8_t) ((p >> 21) & 127u) };
    }

    std::array<std::atomic<uint32_t>, (size_t) capacity> slots {};
    std::atomic<uint64_t> written { 0 };
    uint64_t readCount = 0;   // message thread only
};

} // namespace loom
