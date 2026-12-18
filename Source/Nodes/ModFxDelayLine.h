#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <vector>

namespace loom
{

/**
    Modulated stereo delay line for Flanger and Chorus.

    DESIGN NOTE: Hermite, since linear dulls highs unevenly.

    Read each channel before writing, then advance().
    Keep delay >= minDelaySamples.
    Only prepare() allocates.
*/
class ModFxDelayLine
{
public:
    static constexpr float minDelaySamples = 3.0f;

    void prepare (int longestDelaySamples)
    {
        // Plus the Hermite window.
        const auto size = juce::nextPowerOfTwo (juce::jmax (8, longestDelaySamples + 4));
        for (auto& line : lines)
            line.assign ((size_t) size, 0.0f);
        mask = size - 1;
        writeIndex = 0;
    }

    bool isPrepared() const noexcept { return mask != 0; }

    void clear() noexcept
    {
        for (auto& line : lines)
            std::fill (line.begin(), line.end(), 0.0f);
    }

    // Longest delay without wrapping onto new samples.
    float maxDelaySamples() const noexcept { return (float) (mask - 3); }

    float read (int channel, float delaySamples) const noexcept
    {
        const auto& line = lines[(size_t) channel];
        const int whole = (int) delaySamples;
        const float frac = delaySamples - (float) whole;

        // One sample newer to two older.
        const auto at = [&] (int samplesAgo) { return line[(size_t) ((writeIndex - samplesAgo) & mask)]; };
        const float xm1 = at (whole - 1);
        const float x0 = at (whole);
        const float x1 = at (whole + 1);
        const float x2 = at (whole + 2);

        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * frac + c2) * frac + c1) * frac + x0;
    }

    void write (int channel, float value) noexcept { lines[(size_t) channel][(size_t) writeIndex] = value; }

    void advance() noexcept { writeIndex = (writeIndex + 1) & mask; }

private:
    std::array<std::vector<float>, 2> lines;
    int mask = 0;
    int writeIndex = 0;
};

} // namespace loom
