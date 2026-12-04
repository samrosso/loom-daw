#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace loom
{

/**
    Stereo delay-line pitch shifter for FdnReverb's shimmer loop. Pure DSP,
    no allocation outside prepare().

    Two read taps per side sweep through a short window at the speed the
    pitch ratio asks for, half a window apart, each under a Hann gain. The
    two Hann windows always sum to one, so a steady input keeps its level.
    This is the classic, cheap shifter: it smears transients, which inside
    a reverb tail is exactly what nobody can hear.

    read() is called before write() within a sample, so every tap sits at
    least one sample behind the newest write.
*/
class ShimmerShifter
{
public:
    static constexpr double windowSeconds = 0.06;

    void prepare (double sampleRate)
    {
        window = (float) std::max (64.0, windowSeconds * sampleRate);
        int size = 1;
        while (size < (int) window + 8)
            size <<= 1;
        for (auto& b : buffer)
            b.assign ((size_t) size, 0.0f);
        mask = size - 1;
        reset();
    }

    void reset() noexcept
    {
        for (auto& b : buffer)
            std::fill (b.begin(), b.end(), 0.0f);
        writePos = 0;
        phase = 0.0f;
    }

    void setSemitones (float semitones) noexcept
    {
        // Each sample the read point moves (1 - ratio) samples relative to
        // the write point, which is a phase step of that over the window.
        const float ratio = std::pow (2.0f, semitones / 12.0f);
        phaseStep = (1.0f - ratio) / window;
    }

    // The shifted signal for this sample, from what was written before it.
    void read (float& outL, float& outR) noexcept
    {
        constexpr float twoPi = 6.2831853f;
        const float phaseB = phase + 0.5f >= 1.0f ? phase - 0.5f : phase + 0.5f;
        const float gainA = 0.5f - 0.5f * std::cos (twoPi * phase);
        const float gainB = 1.0f - gainA;
        const float delayA = 1.0f + phase * window;
        const float delayB = 1.0f + phaseB * window;

        outL = gainA * tap (0, delayA) + gainB * tap (0, delayB);
        outR = gainA * tap (1, delayA) + gainB * tap (1, delayB);

        phase += phaseStep;
        if (phase >= 1.0f)
            phase -= 1.0f;
        else if (phase < 0.0f)
            phase += 1.0f;
    }

    void write (float l, float r) noexcept
    {
        buffer[0][(size_t) writePos] = l;
        buffer[1][(size_t) writePos] = r;
        writePos = (writePos + 1) & mask;
    }

private:
    float tap (int ch, float delay) const noexcept
    {
        const int whole = (int) delay;
        const float frac = delay - (float) whole;
        const auto& b = buffer[(size_t) ch];
        const float newer = b[(size_t) ((writePos - whole) & mask)];
        const float older = b[(size_t) ((writePos - whole - 1) & mask)];
        return newer + frac * (older - newer);
    }

    std::array<std::vector<float>, 2> buffer;
    int mask = 0;
    int writePos = 0;
    float window = 2880.0f;
    float phase = 0.0f;
    float phaseStep = 0.0f;
};

} // namespace loom
