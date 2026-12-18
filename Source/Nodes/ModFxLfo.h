#pragma once

#include "ModRateLimits.h"
#include "PlayheadJumpDetector.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

namespace loom
{

/**
    Sweep LFO for Phaser and Flanger.

    DESIGN NOTE: synced phase locks on play and jumps.
    Stopped doesn't pin phase, for live input.

    Audio thread only, no allocation.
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

    // Once per block. Returns the phase increment.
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

    // Returns this sample's phase, then advances.
    double next (double increment) noexcept
    {
        const double current = phase;
        phase += increment;
        if (phase >= 1.0)
            phase -= std::floor (phase);
        return current;
    }

    double getPhase() const noexcept { return phase; }

    // Bipolar sine, `turns` in cycles.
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
