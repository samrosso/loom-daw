#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>

namespace loom
{

/**
    Detects seeks and loop wraps.

    DESIGN NOTE: compares sample continuity.
    Nodes only see an AudioPlayHead.
    Tempo changes aren't jumps.

    Call update() once, before early returns.
*/
class PlayheadJumpDetector
{
public:
    // Playing now and before, but not contiguous.
    bool update (const juce::Optional<juce::AudioPlayHead::PositionInfo>& position, int numSamples) noexcept
    {
        if (! position.hasValue() || ! position->getIsPlaying())
        {
            havePrevious = false;
            return false;
        }

        const auto samples = position->getTimeInSamples();
        if (! samples.hasValue())
        {
            havePrevious = false;
            return false;
        }

        // A frozen play head is not a jump.
        const bool jumped = havePrevious && *samples != expectedNextStart && *samples != previousStart;
        previousStart = *samples;
        expectedNextStart = *samples + numSamples;
        havePrevious = true;
        return jumped;
    }

    void reset() noexcept { havePrevious = false; }

private:
    bool havePrevious = false;
    int64_t expectedNextStart = 0;
    int64_t previousStart = 0;
};

} // namespace loom
