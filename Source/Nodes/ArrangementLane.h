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
    Arrangement panel: what a MidiSwitch or AudioSwitch processor needs to
    follow its arrangement lane, and the audio-thread logic that walks it.
    See the removed spec 2026-11-05-arrangement-panel-design (git history),
    "Switch processors".

    The message thread (ProjectController::publishArrangementLanes)
    flattens the lane (ArrangementFlatten.h) into an ArrangementLaneSnapshot
    and publishes it through an ArrangementLaneExchange. The processor reads
    the latest snapshot each block and hands it to its own
    ArrangementLaneFollower, which reports which segments the block enters
    and where. The processor then applies them with its own switching code.
    Everything here is fixed-size: no allocation, no lock.
*/

// Raw values match ArrangementSegmentKind (Source/Arrangement/ArrangementTypes.h).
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

    // False when the node has no lane or the song is empty: the processor
    // then behaves exactly as it did before the arrangement existed.
    bool enabled = false;

    // False while a live manual pick has detached the lane (until Stop or
    // Resume): the processor ignores the lane entirely and runs its Mode.
    bool attached = true;

    double songLengthBeats = 0.0;
    int count = 0;
    std::array<Segment, maxSegments> segments {};
};

// Message-thread write, audio-thread read, through a TripleBuffer (exchange
// scheme, see its class comment). Written only on a real edit, a detach, a
// Resume or a Stop, never at audio rate. It replaced a round-robin of three
// slots and one published index, which a fast burst of publishes could lap
// mid-read.
class ArrangementLaneExchange
{
public:
    void publish (const ArrangementLaneSnapshot& next) noexcept
    {
        lanes.writeBuffer() = next;
        lanes.publish();
    }

    // Audio thread, once per block. True when a fresh snapshot was claimed,
    // which lets the follower notice an edit.
    bool acquireLatest() noexcept { return lanes.acquireLatest(); }
    [[nodiscard]] const ArrangementLaneSnapshot& latest() const noexcept { return lanes.readBuffer(); }

private:
    TripleBuffer<ArrangementLaneSnapshot> lanes;
};

/**
    Audio-thread walker over one lane. Per playing block:

    1. Finds the segment containing the block start. Entering it is
       reported at sample 0 when it differs from the segment the last block
       ended in, or after a jump (a seek or loop wrap: "re-resolve from the
       new position as if entering that segment"), or on the first block the
       lane takes control (Play, Resume, the node joining the arrangement).
    2. Reports every further segment boundary inside the block at its own
       sample offset. The engine's sub-block clamp already keeps blocks
       short, but the loop is written for any number.

    A fresh snapshot with no jump only re-enters the segment in effect when
    its value actually changed, so an unrelated edit while playing never
    restarts an Auto segment's Rotation.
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

    // Stop, a disabled or detached lane: the next block that follows the
    // lane again enters its segment from scratch.
    void reset() noexcept
    {
        currentIndex = -1;
    }

    // True when the lane is following and the segment in effect at the end
    // of the last processed block is an Input or Off segment: the node's
    // own mode logic must not run.
    [[nodiscard]] bool isHoldingInputOrOff() const noexcept
    {
        return currentIndex >= 0 && currentKind != LaneSegmentKind::Auto;
    }

    [[nodiscard]] bool isFollowing() const noexcept { return currentIndex >= 0; }

    // Returns how many entries were written to `out`, in sample order.
    // `snapshotChanged` is true when this block claimed a fresh snapshot
    // (ArrangementLaneExchange::acquireLatest). The caller claims every
    // block it calls this, so no edit is ever missed.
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
            // Outside the song (an edit shortened it under the play head):
            // nothing to follow until the transport's own song-end check.
            currentIndex = -1;
            return 0;
        }

        int count = 0;
        const auto& startSeg = lane.segments[(size_t) startIndex];
        const bool firstBlock = currentIndex < 0;
        const bool sameValue = startSeg.kind == currentKind && startSeg.inputPort == currentPort;

        bool enter = firstBlock || jumped || startIndex != currentIndex;
        if (enter && ! firstBlock && ! jumped && snapshotChanged && sameValue)
            enter = false;   // an edit elsewhere in the lane, same value here: keep running

        if (snapshotChanged && ! enter && ! sameValue)
            enter = true;    // an edit changed the segment under the play head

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

    // Largest i with segments[i].startPpq <= ppq, or -1 when `ppq` is past
    // the song end. Binary search over a sorted array: no allocation.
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
