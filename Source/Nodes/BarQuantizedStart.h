#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>
#include <cmath>

namespace loom
{

/**
    "Start recording at the next bar line" for one recording channel: Ctrl+
    click on a record-arm button (RecorderNode.tsx's Arm, MixerNode.tsx's
    R). Shared by RecorderProcessor and StereoTakeWriter.

    The message thread only raises or clears `requested`. The audio thread
    works out the bar line itself from the play head, the first block it
    could start recording, so the target always matches the transport
    position the take will actually start from. Header-only, no allocation,
    no lock: everything below the atomic is audio-thread-only state.

    DESIGN NOTE, bars follow the meter map: the bar line comes from the
    play head's own bar start and time signature (TransportState reports
    both from the arrangement's time signature changes). A play head that
    reports neither gets the old fixed 4/4 bar, a multiple of 4 PPQ.

    DESIGN NOTE, the target is held in PPQ, not samples: a tempo change while
    waiting moves the bar line in samples, not in beats.

    DESIGN NOTE, a missed bar waits for the next one: if the bar line passes
    without the take starting (its writer was not prepared in time), the
    target moves to the following bar rather than starting late, so channels
    armed together stay aligned with each other and with the grid.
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

    // Audio thread, only on a block where recording could start. The sample
    // offset in this block at which the take may begin: 0 when no bar wait
    // is pending, `numSamples` when the bar line is in a later block (or the
    // play head can't tell where the bar is).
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

        // DESIGN NOTE, arrangement panel held-state audit: a target more
        // than a bar ahead can only mean the clock jumped backward (a seek
        // or a loop wrap) while waiting. It used to keep waiting for that
        // old bar line, which a short loop might never reach. Recompute it,
        // so the take still starts on the next bar line after the jump.
        if (! targetKnown || targetPpq < blockStart - tolerance || targetPpq > blockStart + barLength + tolerance)
        {
            targetPpq = nextBarLine (blockStart, barLength, barOrigin);
            targetKnown = true;
        }

        if (targetPpq >= blockEnd)
            return numSamples;

        const auto offset = (int) std::llround ((targetPpq - blockStart) / beatsPerSample);
        return juce::jlimit (0, numSamples - 1, offset);
    }

    // Audio thread: the take started, the wait is over.
    void consume() noexcept
    {
        requested.store (false, std::memory_order_release);
        targetKnown = false;
    }

    // Audio thread, on any block where recording can't start (disarmed or
    // stopped). Stop rewinds the transport, so a target computed before it
    // would point at the wrong bar after the next Play.
    void forgetTarget() noexcept { targetKnown = false; }

    // Audio thread, stateless: the sample offset in this block of the first
    // bar line at or after its first sample, `numSamples` when that line is
    // in a later block, -1 when the play head can't tell (no position,
    // tempo or PPQ). Ctrl+click Mute (MixerProcessor) uses this directly: a
    // mute switch has nothing to prepare, so it needs no held target.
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
    // A start exactly on a bar line (Play from the top) counts as that
    // bar, hence the small tolerance.
    static constexpr double tolerance = 1.0e-9;

    // The play head's own bar, when it reports one (TransportState does,
    // through the meter map). Meter changes only ever fall on bar lines, so
    // the next bar line is always this bar's start plus its length. Without
    // one, the caller's fixed 4-beat bar from beat 0 stands.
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
};

} // namespace loom
