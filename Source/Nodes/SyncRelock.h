#pragma once

#include <juce_core/juce_core.h>

#include <atomic>

namespace loom
{

/**
    Detects user edits of synced Rate or Sync.
    so the source re-locks to bars.

    DESIGN NOTE, user edit versus modulation:
    modulated, only base-value changes are edits.

    Audio state plus two message-written atomics.
*/
class SyncRelockDetector
{
public:
    // Message thread. The router's cell is never freed.
    void setRateBaseCell (const std::atomic<float>* cell) noexcept { baseCell.store (cell, std::memory_order_release); }

    // Message thread, from ParameterizedNode::setParamModulated.
    void setRateModulated (int mode) noexcept { modMode.store (mode, std::memory_order_relaxed); }

    // Audio thread, once per block, before phase lock.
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
    Crossfades an edit re-lock to avoid clicks.
    process() must run every sample.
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

    // Audio thread: the next process() call fades from the last output.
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
