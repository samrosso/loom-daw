#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>
#include <cmath>

namespace loom
{

/**
    Starts recording at the next bar line.
    Message thread requests; audio thread resolves.

    DESIGN NOTE: bars follow the meter map, else 4/4.
    DESIGN NOTE: the target is PPQ, not samples.
    DESIGN NOTE: a missed bar waits for the next.
*/
class BarQuantizedStart
{
public:
    static constexpr double beatsPerBar = 4.0;

    // Message thread.
    void request() noexcept { requested.store (true, std::memory_order_release); }
    void cancel() noexcept { requested.store (false, std::memory_order_release); }

    // Any thread.
    [[nodiscard]] bool isPending() const noexcept { return requested.load (std::memory_order_acquire); }

    // Audio thread, when recording could start.
    // 0 = no wait, `numSamples` = later block.
    int startOffset (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position, double sampleRate,
                     int numSamples) noexcept
    {
        if (! requested.load (std::memory_order_acquire))
        {
            targetKnown = false;
            return 0;
        }

        if (! position.hasValue() || sampleRate <= 0.0)
            return numSamples;

        const auto ppq = position->getPpqPosition();
        const auto bpm = position->getBpm();
        if (! ppq.hasValue() || ! bpm.hasValue() || *bpm <= 0.0)
            return numSamples;

        const double beatsPerSample = *bpm / (60.0 * sampleRate);
        const double blockStart = *ppq;
        const double blockEnd = blockStart + numSamples * beatsPerSample;

        double barLength = beatsPerBar;
        double barOrigin = 0.0;
        barGrid (*position, barLength, barOrigin);

        // DESIGN NOTE: backward jumps recompute the target.
        // Else a target at loop end never arrives.
        if (! targetKnown || blockStart < previousBlockStart - tolerance
            || targetPpq < blockStart - tolerance || targetPpq > blockStart + barLength + tolerance)
        {
            targetPpq = nextBarLine (blockStart, barLength, barOrigin);
            targetKnown = true;
        }
        previousBlockStart = blockStart;

        if (targetPpq >= blockEnd)
            return numSamples;

        const auto offset = (int) std::llround ((targetPpq - blockStart) / beatsPerSample);
        return juce::jlimit (0, numSamples - 1, offset);
    }

    // Audio thread: take started.
    void consume() noexcept
    {
        requested.store (false, std::memory_order_release);
        targetKnown = false;
    }

    // Audio thread, disarmed or stopped.
    // Stop rewinds, so old targets are wrong.
    void forgetTarget() noexcept { targetKnown = false; }

    // Offset of the first bar line in this block.
    // `numSamples` if later, -1 if unknown.
    static int nextBarLineOffset (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position,
                                  double sampleRate, int numSamples) noexcept
    {
        if (! position.hasValue() || sampleRate <= 0.0 || numSamples <= 0)
            return -1;

        const auto ppq = position->getPpqPosition();
        const auto bpm = position->getBpm();
        if (! ppq.hasValue() || ! bpm.hasValue() || *bpm <= 0.0)
            return -1;

        double barLength = beatsPerBar;
        double barOrigin = 0.0;
        barGrid (*position, barLength, barOrigin);

        const double beatsPerSample = *bpm / (60.0 * sampleRate);
        const double target = nextBarLine (*ppq, barLength, barOrigin);
        if (target >= *ppq + numSamples * beatsPerSample)
            return numSamples;

        const auto offset = (int) std::llround ((target - *ppq) / beatsPerSample);
        return juce::jlimit (0, numSamples - 1, offset);
    }

private:
    // A start on a bar line counts.
    static constexpr double tolerance = 1.0e-9;

    // Use the play head's bar, else the 4-beat fallback.
    static void barGrid (const juce::AudioPlayHead::PositionInfo& position, double& barLength, double& barOrigin) noexcept
    {
        const auto lastBarStart = position.getPpqPositionOfLastBarStart();
        const auto signature = position.getTimeSignature();
        if (lastBarStart.hasValue() && signature.hasValue() && signature->numerator > 0 && signature->denominator > 0)
        {
            barLength = signature->numerator * 4.0 / signature->denominator;
            barOrigin = *lastBarStart;
        }
    }

    static double nextBarLine (double fromPpq, double barLength, double barOrigin) noexcept
    {
        return barOrigin + std::ceil ((fromPpq - barOrigin) / barLength - tolerance) * barLength;
    }

    std::atomic<bool> requested { false };
    bool targetKnown = false;
    double targetPpq = 0.0;
    double previousBlockStart = 0.0;
};

} // namespace loom
