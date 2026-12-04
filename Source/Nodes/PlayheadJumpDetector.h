#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>

namespace loom
{

/**
    Tells a processor that the transport clock jumped since its last block:
    a seek, a loop wrap, or anything else that moved the play head somewhere
    other than where the previous block ended. Arrangement panel design,
    "Verify during implementation".

    DESIGN NOTE, sample continuity instead of TransportState::getJumpCount:
    a node only ever sees a bare juce::AudioPlayHead through getPlayHead(),
    and many tests drive processors with a plain TransportState or none at
    all. Comparing this block's start sample with the previous block's end
    sample needs nothing but the standard PositionInfo, and for Loom's own
    transport it fires on exactly the same events the jump counter counts
    (an applied seek, a loop wrap; an end-of-song stop is a stop, which every
    processor already handles). A tempo change keeps the sample clock
    continuous, so it is correctly not a jump.

    Audio thread only, header-only, no allocation. Call update() once per
    block, before any early return the processor might take, so a skipped
    block can't masquerade as a jump on the next one.
*/
class PlayheadJumpDetector
{
public:
    // True when this block is playing, the previous block was playing too,
    // and this block does not start where that one ended.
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

        // A play head that did not move at all since the last block is a
        // host that is not advancing its clock (plenty of offline tests
        // render several blocks against one fixed position), not a jump.
        // Treating it as one would re-run every jump response each block.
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
