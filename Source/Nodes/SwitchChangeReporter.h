#pragma once

#include "../Graph/GraphTypes.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    Automation record (the removed spec 2026-11-07-automation-record-design (git history), "Clips hook"): a Clips node's active-input changes, reported
    from the audio thread with the song position they landed on.

    Owned by MidiSwitchOutputProcessor and AudioSwitchProcessor. The
    message thread turns reporting on when a switch take latches and off at
    its close (setEnabled), and drains the queue on the 30Hz tick and before
    every close. A lock-free single-producer single-consumer queue, a
    juce::AbstractFifo like MidiControllerHub's; a full queue drops the
    event rather than block the audio thread.

    The audio side calls beginBlock() once a block before any switch,
    noteSwitch() at each switch's sample offset, and endBlock() once the
    block's switching is done. One change at most is reported per block:
    the input in effect at the block's end, at the last switch's offset.
    That is sample-exact for every landing the grid or the lane makes.
*/
struct SwitchInputChange
{
    double ppq = 0.0;
    PortId port = 0;   // 0: nothing plays (Off or a Stop pick)
};

class SwitchChangeReporter
{
public:
    static constexpr int capacity = 32;

    // Message thread.
    void setEnabled (bool on) noexcept { enabled.store (on, std::memory_order_release); }

    // Message thread: moves every queued change into `out`.
    void drain (std::vector<SwitchInputChange>& out)
    {
        const auto scope = fifo.read (fifo.getNumReady());
        for (int i = 0; i < scope.blockSize1; ++i)
            out.push_back (slots[(size_t) (scope.startIndex1 + i)]);
        for (int i = 0; i < scope.blockSize2; ++i)
            out.push_back (slots[(size_t) (scope.startIndex2 + i)]);
    }

    // Audio thread, once a block before any switch.
    void beginBlock (PortId activeAtStart) noexcept
    {
        enabledNow = enabled.load (std::memory_order_acquire);
        if (enabledNow && ! wasEnabled)
            reported = activeAtStart;   // the take already holds the input at the click
        wasEnabled = enabledNow;
        lastSwitchOffset = 0;
    }

    // Audio thread, at every switch.
    void noteSwitch (int sampleOffset) noexcept { lastSwitchOffset = sampleOffset; }

    // Audio thread, after the block's switching, playing blocks only.
    void endBlock (PortId activeAtEnd, double blockStartPpq, double samplesPerBeat) noexcept
    {
        if (! enabledNow || activeAtEnd == reported || samplesPerBeat <= 0.0)
            return;
        reported = activeAtEnd;

        const auto scope = fifo.write (1);
        if (scope.blockSize1 > 0)
            slots[(size_t) scope.startIndex1] = { blockStartPpq + (double) lastSwitchOffset / samplesPerBeat, activeAtEnd };
        // else: full, the event is dropped
    }

private:
    juce::AbstractFifo fifo { capacity };
    std::array<SwitchInputChange, capacity> slots {};
    std::atomic<bool> enabled { false };

    // Audio thread only.
    bool wasEnabled = false;
    bool enabledNow = false;
    PortId reported = 0;
    int lastSwitchOffset = 0;
};

} // namespace loom
