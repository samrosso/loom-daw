#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>

namespace loom
{

/**
    Lane following for MidiSwitch and AudioSwitch.

    Message thread publishes a flattened ArrangementLaneSnapshot.
    The processor's follower reports segments each block entered.
    Fixed-size: no allocation, no lock.
*/

// Raw values match ArrangementSegmentKind.
enum class LaneSegmentKind : uint8_t
{
    Input = 0,
    Off = 1,
    Auto = 2
};

struct ArrangementLaneSnapshot
{
    static constexpr int maxSegments = 1024;   // arrangementLimits::maxFlatSegments

    struct Segment
    {
        double startPpq = 0.0;
        LaneSegmentKind kind = LaneSegmentKind::Auto;
        PortId inputPort = 0;
    };

    // False without a lane or song.
    bool enabled = false;

    // False while a live pick has detached it.
    bool attached = true;

    double songLengthBeats = 0.0;
    int count = 0;
    std::array<Segment, maxSegments> segments {};
};

// Message thread writes, audio reads, via TripleBuffer.
// Written only on edits, never at audio rate.
class ArrangementLaneExchange
{
public:
    void publish (const ArrangementLaneSnapshot& next) noexcept
    {
        lanes.writeBuffer() = next;
        lanes.publish();
    }

    // Audio thread, once per block. True if fresh.
    bool acquireLatest() noexcept { return lanes.acquireLatest(); }
    [[nodiscard]] const ArrangementLaneSnapshot& latest() const noexcept { return lanes.readBuffer(); }

private:
    TripleBuffer<ArrangementLaneSnapshot> lanes;
};

/**
    Audio-thread walker over one lane.

    Reports changed starting segments, then each boundary.
    An unrelated edit never restarts a segment.
*/
class ArrangementLaneFollower
{
public:
    static constexpr int maxEntriesPerBlock = 64;

    struct Entry
    {
        int sampleOffset = 0;
        LaneSegmentKind kind = LaneSegmentKind::Auto;
        PortId inputPort = 0;
    };

    // Next following block enters from scratch.
    void reset() noexcept
    {
        currentIndex = -1;
    }

    // True in an Input or Off segment.
    // Node mode logic must not run then.
    [[nodiscard]] bool isHoldingInputOrOff() const noexcept
    {
        return currentIndex >= 0 && currentKind != LaneSegmentKind::Auto;
    }

    [[nodiscard]] bool isFollowing() const noexcept { return currentIndex >= 0; }

    // Returns entries written to `out`, in order.
    // Caller must claim snapshots every block.
    int process (const ArrangementLaneSnapshot& lane, bool snapshotChanged, double blockStartPpq, double blockEndPpq,
                 double samplesPerBeat, int numSamples, bool jumped,
                 std::array<Entry, maxEntriesPerBlock>& out) noexcept
    {
        if (! lane.enabled || ! lane.attached || lane.count <= 0)
        {
            currentIndex = -1;
            return 0;
        }

        const int startIndex = indexAt (lane, blockStartPpq);
        if (startIndex < 0)
        {
            // Past the song end: nothing to follow.
            currentIndex = -1;
            return 0;
        }

        int count = 0;
        const auto& startSeg = lane.segments[(size_t) startIndex];
        const bool firstBlock = currentIndex < 0;
        const bool sameValue = startSeg.kind == currentKind && startSeg.inputPort == currentPort;

        bool enter = firstBlock || jumped || startIndex != currentIndex;
        if (enter && ! firstBlock && ! jumped && snapshotChanged && sameValue)
            enter = false;   // same value here: keep running

        if (snapshotChanged && ! enter && ! sameValue)
            enter = true;    // segment under the playhead changed

        if (enter)
            out[(size_t) count++] = { 0, startSeg.kind, startSeg.inputPort };

        setCurrent (lane, startIndex);

        for (int next = startIndex + 1; next < lane.count && count < maxEntriesPerBlock; ++next)
        {
            const auto& seg = lane.segments[(size_t) next];
            if (seg.startPpq >= blockEndPpq)
                break;

            const int offset = juce::jlimit (0, numSamples - 1,
                                             (int) std::llround ((seg.startPpq - blockStartPpq) * samplesPerBeat));
            out[(size_t) count++] = { offset, seg.kind, seg.inputPort };
            setCurrent (lane, next);
        }

        return count;
    }

private:
    int currentIndex = -1;
    LaneSegmentKind currentKind = LaneSegmentKind::Auto;
    PortId currentPort = 0;

    void setCurrent (const ArrangementLaneSnapshot& lane, int index) noexcept
    {
        currentIndex = index;
        currentKind = lane.segments[(size_t) index].kind;
        currentPort = lane.segments[(size_t) index].inputPort;
    }

    static int indexAt (const ArrangementLaneSnapshot& lane, double ppq) noexcept
    {
        constexpr double epsilon = 1.0e-9;
        if (ppq >= lane.songLengthBeats - epsilon)
            return -1;

        int lo = 0;
        int hi = lane.count - 1;
        int found = 0;
        while (lo <= hi)
        {
            const int mid = (lo + hi) / 2;
            if (lane.segments[(size_t) mid].startPpq <= ppq + epsilon)
            {
                found = mid;
                lo = mid + 1;
            }
            else
            {
                hi = mid - 1;
            }
        }
        return found;
    }
};

} // namespace loom
