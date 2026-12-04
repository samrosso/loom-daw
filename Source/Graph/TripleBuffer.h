#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    Lock-free snapshot hand-off, one writer, one reader.
    Exchange scheme as in ModulationRouter.
    Round-robin slots let fast writers lap the reader.

    Writer: fill writeBuffer() fully, then publish().
    The next buffer holds stale data; rewrite everything.
    Reader: acquireLatest() once per pass; true means new.
*/
template <typename T>
class TripleBuffer
{
public:
    // Writer thread only.
    [[nodiscard]] T& writeBuffer() noexcept { return slots[(size_t) writeSlot]; }

    // Writer thread only. Wait-free.
    void publish() noexcept
    {
        const auto newState = (uint8_t) ((writeSlot << indexShift) | dirtyBit);
        writeSlot = spareState.exchange (newState, std::memory_order_acq_rel) >> indexShift;
    }

    // Reader only, wait-free. Only it clears dirty.
    bool acquireLatest() noexcept
    {
        if ((spareState.load (std::memory_order_acquire) & dirtyBit) == 0)
            return false;

        const auto newState = (uint8_t) (readSlot << indexShift);
        readSlot = spareState.exchange (newState, std::memory_order_acq_rel) >> indexShift;
        return true;
    }

    // Reader thread only.
    [[nodiscard]] const T& readBuffer() const noexcept { return slots[(size_t) readSlot]; }

private:
    static constexpr uint8_t dirtyBit = 0b001;
    static constexpr int indexShift = 1;

    std::array<T, 3> slots {};
    std::atomic<uint8_t> spareState { 0u };   // slot 0, not dirty.
    int writeSlot = 1;                        // writer thread only.
    int readSlot = 2;                         // reader thread only.
};

} // namespace loom
