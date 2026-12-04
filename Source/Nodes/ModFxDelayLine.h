#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <vector>

namespace loom
{

/**
    The stereo modulated delay line shared by FlangerProcessor and
    ChorusProcessor: one power-of-two ring per channel and one write index,
    read with 4-point Hermite interpolation.

    DESIGN NOTE, Hermite: it keeps the top end steady while the delay moves.
    Linear interpolation dulls highs by an amount that varies with the
    fractional delay, which itself sounds like a second, unwanted
    modulation. An integer delay returns the stored sample exactly.

    Per sample, a caller reads each channel before writing it, then calls
    advance() once for all channels. The read is taken before this sample's
    write, so a read at d samples returns the value written d samples ago
    and the loop delay of any feedback through the line is d itself. Keep
    d >= minDelaySamples, so the Hermite window never touches the slot
    being written.

    prepare() allocates (message thread, prepareToPlay). Everything else is
    audio thread only, no allocation.
*/
class ModFxDelayLine
{
public:
    static constexpr float minDelaySamples = 3.0f;

    void prepare (int longestDelaySamples)
    {
        // The longest read plus the Hermite window's two samples either side.
        const auto size = juce::nextPowerOfTwo (juce::jmax (8, longestDelaySamples + 4));
        for (auto& line : lines)
            line.assign ((size_t) size, 0.0f);
        mask = size - 1;
        writeIndex = 0;
    }

    bool isPrepared() const noexcept { return mask != 0; }

    // The longest delay read() can serve without wrapping onto new samples.
    float maxDelaySamples() const noexcept { return (float) (mask - 3); }

    float read (int channel, float delaySamples) const noexcept
    {
        const auto& line = lines[(size_t) channel];
        const int whole = (int) delaySamples;
        const float frac = delaySamples - (float) whole;

        // Points one sample newer to two samples older than `whole` samples ago.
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
