#pragma once

#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

/**
    Tells a tempo-synced Control source (Lfo, CurveLfo, NoiseModulator) that
    the user edited its synced Rate or its Sync toggle, so it re-locks its
    phase onto the bar grid during playback instead of carrying the old
    phase over to the new length.

    DESIGN NOTE, user edit versus modulation: both reach the processor
    through setParamValue, the knob from the message thread and the
    ModulationRouter from the audio thread, so the value alone cannot tell
    them apart. What can is GraphModel's own bookkeeping:
      - setParamModulated reports whether any route (Control edge, MIDI
        mapping, automation curve) drives the Rate. While none does, every
        change of the length is a user edit (knob, undo, preset).
      - While one does, the length moves every block, but a knob edit also
        writes the router's base-value cell for that param (GraphModel::
        setParam). A change of that cell is the user edit; a change of the
        delivered length alone is modulation and never re-locks.
    A change of the modulated mode itself only resyncs, so attaching or
    removing a route never re-locks on its own. The Sync toggle is stepped,
    never a modulation target, so any change of it is an edit.

    Audio-thread state, plus two message-thread-written atomics. Never
    allocates.
*/
class SyncRelockDetector
{
public:
    // Message thread: the router's base-value cell for the synced Rate
    // param. Router-owned and never freed, see LfoProcessor.h's output cell
    // DESIGN NOTE.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { baseCell.store (cell, std::memory_order_release); }

    // Message thread, from ParameterizedNode::setParamModulated.
    void setRateModulated (int mode) noexcept { modMode.store (mode, std::memory_order_relaxed); }

    // Audio thread, once per block, before any phase lock. True when the
    // user edited the synced Rate or flipped Sync since the last block.
    bool update (bool synced, double lengthBeats) noexcept
    {
        const int mode = modMode.load (std::memory_order_relaxed);
        const auto* cell = baseCell.load (std::memory_order_acquire);
        const float base = cell != nullptr ? cell->load (std::memory_order_acquire) : 0.0f;

        bool edited = false;
        if (primed)
        {
            if (synced != lastSynced)
                edited = true;
            else if (synced && mode == lastMode)
                edited = mode == 0 ? lengthBeats != lastLength
                                   : (cell != nullptr && base != lastBase);
        }

        primed = true;
        lastSynced = synced;
        lastLength = lengthBeats;
        lastBase = base;
        lastMode = mode;
        return edited;
    }

    void reset() noexcept { primed = false; }

private:
    std::atomic<const std::atomic<float>*> baseCell { nullptr };
    std::atomic<int> modMode { 0 };

    bool primed = false;
    bool lastSynced = false;
    double lastLength = 0.0;
    float lastBase = 0.0f;
    int lastMode = 0;
};

/**
    Declicks an edit re-lock (SyncRelockDetector): the output crossfades
    from the last value before the jump to the new phase's output over
    fadeSeconds, a convex mix, so it never leaves the range both ends are in.
    Only the edit re-lock uses it; Play and transport jumps re-lock as they
    always did. process() runs every sample, so `held` is always the
    previous output.
*/
class RelockDeclick
{
public:
    static constexpr double fadeSeconds = 0.01;

    void prepare (double sampleRate) noexcept
    {
        length = juce::jmax (1, (int) std::lround (sampleRate * fadeSeconds));
        remaining = 0;
        pending = false;
        primed = false;
    }

    // Audio thread: the next process() call starts a fade from the last output.
    void trigger() noexcept { pending = primed; }

    float process (float value) noexcept
    {
        if (pending)
        {
            held = last;
            remaining = length;
            pending = false;
        }

        if (remaining > 0)
        {
            const float w = (float) remaining / (float) length;
            value += (held - value) * w;
            --remaining;
        }

        last = value;
        primed = true;
        return value;
    }

private:
    float last = 0.0f;
    float held = 0.0f;
    int length = 441;
    int remaining = 0;
    bool pending = false;
    bool primed = false;
};

} // namespace loom
