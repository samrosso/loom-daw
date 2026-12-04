#pragma once

#include "PlayheadJumpDetector.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace loom
{

/**
    The sweep LFO shared by PhaserProcessor and FlangerProcessor: one phase
    in [0, 1) turns, free-running at Rate Hz or tempo-synced to a cycle
    length in beats.

    DESIGN NOTE, sync: synced, the cycle is lengthBeats long at the play
    head's tempo (120 BPM with no host tempo, the LfoProcessor fallback).
    While the transport plays, the first block (and the first block after a
    seek or loop wrap, via PlayheadJumpDetector) locks phase to
    ppq / lengthBeats, so every synced effect on the same length sweeps in
    step with the bar grid and with each other. After the lock, phase
    integrates per sample at the current tempo, which also follows tempo-map
    changes. Unlike LfoProcessor, a stopped transport does NOT pin phase to
    0: these are audio effects, and live input still passes through them
    while stopped, so the sweep keeps moving at the synced rate.

    Audio thread only, header-only, no allocation.
*/
class ModFxLfo
{
public:
    void prepare (double sampleRate) noexcept
    {
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        phase = 0.0;
        lockedToTransport = false;
        jumpDetector.reset();
    }

    // Once per block, before the sample loop. Returns the per-sample phase
    // increment for this block.
    double beginBlock (juce::AudioPlayHead* playHead, int numSamples, bool synced,
                       float rateHz, float lengthBeats) noexcept
    {
        double bpm = 120.0;
        bool playing = false;
        bool jumped = false;
        double ppq = 0.0;

        if (playHead != nullptr)
        {
            if (const auto position = playHead->getPosition(); position.hasValue())
            {
                if (const auto bpmOpt = position->getBpm(); bpmOpt.hasValue() && *bpmOpt > 0.0)
                    bpm = *bpmOpt;

                jumped = jumpDetector.update (position, numSamples);

                if (const auto ppqOpt = position->getPpqPosition(); ppqOpt.hasValue() && position->getIsPlaying())
                {
                    playing = true;
                    ppq = *ppqOpt;
                }
            }
        }

        double hz;
        if (synced)
        {
            const double length = juce::jmax (minLengthBeats, (double) lengthBeats);
            hz = (bpm / 60.0) / length;

            if (playing && (! lockedToTransport || jumped))
            {
                const double p = ppq / length;
                phase = p - std::floor (p);
                lockedToTransport = true;
            }
        }
        else
        {
            hz = rateHz;
        }

        // Re-lock on the next synced, playing block.
        if (! synced || ! playing)
            lockedToTransport = false;

        return juce::jlimit (0.0, maxHz, hz) / currentSampleRate;
    }

    // Per sample: returns the phase for this sample, then advances it.
    double next (double increment) noexcept
    {
        const double current = phase;
        phase += increment;
        if (phase >= 1.0)
            phase -= std::floor (phase);
        return current;
    }

    double getPhase() const noexcept { return phase; }

    // Bipolar sine at `turns` (any real number of cycles).
    static float sineAt (double turns) noexcept
    {
        return (float) std::sin (juce::MathConstants<double>::twoPi * turns);
    }

    static constexpr double minLengthBeats = 0.25;
    static constexpr double maxHz = 50.0;

private:
    double currentSampleRate = 44100.0;
    double phase = 0.0;
    bool lockedToTransport = false;
    PlayheadJumpDetector jumpDetector;
};

} // namespace loom
