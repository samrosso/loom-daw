#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    One writer thread hands whole snapshots to one reader thread, lock-free,
    with no allocation and no blocking on either side.

    The exchange scheme ModulationRouter uses (see its class comment), not
    the "three slots plus a published index, writer round-robins" shape.
    That older shape lets a writer that publishes three times during one
    read lap the reader and write the very slot it is reading. Here the
    writer and the reader each own one slot outright, and the third (the
    spare) changes hands through one atomic exchange on a packed
    [index:dirty] word. No slot is ever owned by both sides at once, however
    fast the writer publishes.

    Writer: fill writeBuffer() completely, then publish(). After publish()
    writeBuffer() is a different slot holding older data, so the writer must
    rewrite every field it relies on each time.

    Reader: acquireLatest() once per pass, then read readBuffer(). It
    returns true only when it claimed a snapshot newer than the one it held.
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

    // Reader thread only. Wait-free. Only the reader clears the dirty bit,
    // so a dirty load here stays dirty through the exchange: the writer can
    // only swap one dirty snapshot for a newer one.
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
    std::atomic<uint8_t> spareState { 0u };   // slot 0, not dirty
    int writeSlot = 1;                        // writer thread only
    int readSlot = 2;                         // reader thread only
};

} // namespace loom
