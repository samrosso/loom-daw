#pragma once

#include "FdnReverb.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace loom
{

/**
    Stereo early reflections for ReverbProcessor: one tapped delay line fed
    with the mid of the pre-delayed input. Pure DSP, no allocation outside
    prepare().

    Every mode shares one tap pattern (positions, levels, pans) stretched
    over the mode's own span and scaled by Size, so a Room's first echoes
    arrive within 40 ms and an Ambient's spread over 120 ms. Plate has a
    very short span: a real plate has no room around it.

    Tap times ramp linearly across each process() call and are read with
    linear interpolation, so a moving Size knob glides instead of clicking.
    The output runs parallel to the FDN tank, ReverbProcessor sums them.
*/
class EarlyReflections
{
public:
    static constexpr int numTaps = 10;

    static float spanMs (FdnReverb::Mode mode) noexcept
    {
        constexpr std::array<float, FdnReverb::numModes> spans { 40.0f, 60.0f, 90.0f, 15.0f, 120.0f };
        return spans[(size_t) std::clamp ((int) mode, 0, FdnReverb::numModes - 1)];
    }

    // Size 0 keeps a third of the span: still a room, not a flam.
    static float sizeScale (float size) noexcept { return 0.3f + 0.7f * std::clamp (size, 0.0f, 1.0f); }

    // Tap positions as a fraction of the span, with their left and right
    // levels. Irregular spacing, falling level, alternating sides.
    static constexpr std::array<float, numTaps> position { 0.05f, 0.11f, 0.17f, 0.26f, 0.33f, 0.42f, 0.51f, 0.63f, 0.77f, 0.92f };
    static constexpr std::array<float, numTaps> gainL { 1.0f, 0.3f, 0.75f, 0.32f, 0.58f, 0.22f, 0.44f, 0.16f, 0.3f, 0.1f };
    static constexpr std::array<float, numTaps> gainR { 0.4f, 0.85f, 0.35f, 0.66f, 0.25f, 0.52f, 0.2f, 0.38f, 0.12f, 0.24f };

    void prepare (double newSampleRate)
    {
        sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
        const int needed = (int) std::ceil (spanMs (FdnReverb::Mode::Ambient) * 0.001 * sampleRate) + 4;
        int size = 1;
        while (size < needed)
            size <<= 1;
        buffer.assign ((size_t) size, 0.0f);
        mask = size - 1;
        reset();
    }

    void reset() noexcept
    {
        std::fill (buffer.begin(), buffer.end(), 0.0f);
        writePos = 0;
        primed = false;
    }

    // Writes the reflections only. Outputs must not alias inputs.
    void process (const float* inL, const float* inR, float* outL, float* outR, int numSamples,
                  FdnReverb::Mode mode, float size) noexcept
    {
        if (numSamples <= 0)
            return;

        const float targetSpan = spanMs (mode) * sizeScale (size) * 0.001f * (float) sampleRate;
        if (! primed)
        {
            span = targetSpan;
            primed = true;
        }
        const float dSpan = (targetSpan - span) / (float) numSamples;
        const float maxDelay = (float) (buffer.size() - 2);

        for (int n = 0; n < numSamples; ++n)
        {
            buffer[(size_t) writePos] = 0.5f * (inL[n] + inR[n]);
            writePos = (writePos + 1) & mask;
            span += dSpan;

            float l = 0.0f, r = 0.0f;
            for (int t = 0; t < numTaps; ++t)
            {
                const float delay = std::clamp (1.0f + position[(size_t) t] * span, 1.0f, maxDelay);
                const int whole = (int) delay;
                const float frac = delay - (float) whole;
                const float newer = buffer[(size_t) ((writePos - whole) & mask)];
                const float older = buffer[(size_t) ((writePos - whole - 1) & mask)];
                const float x = newer + frac * (older - newer);
                l += gainL[(size_t) t] * x;
                r += gainR[(size_t) t] * x;
            }

            outL[n] = l * outputGain;
            outR[n] = r * outputGain;
        }

        span = targetSpan;
    }

private:
    // Keeps the reflections roughly level with the tank's own output.
    static constexpr float outputGain = 0.6f;

    double sampleRate = 44100.0;
    std::vector<float> buffer;
    int mask = 0;
    int writePos = 0;
    float span = 0.0f;
    bool primed = false;
};

} // namespace loom
