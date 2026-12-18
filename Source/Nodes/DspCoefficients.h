#pragma once

#include <algorithm>
#include <cmath>

namespace loom::dspcoeff
{

// One-pole coefficient reaching ~0.1% error after `seconds`.
inline float onePoleCoeff (double sampleRate, float seconds) noexcept
{
    if (sampleRate <= 0.0 || seconds <= 0.0f)
        return 1.0f;

    return 1.0f - static_cast<float> (std::pow (0.001, 1.0 / std::max (1.0, seconds * sampleRate)));
}

// Per-block decay reaching ~0.1% after `releaseSeconds`.
inline float decayCoeffFor (double sampleRate, int samplesPerBlock, float releaseSeconds) noexcept
{
    if (sampleRate <= 0.0 || samplesPerBlock <= 0)
        return 0.0f;

    const auto blocksPerRelease = (releaseSeconds * sampleRate) / static_cast<double> (samplesPerBlock);
    return static_cast<float> (std::pow (0.001, 1.0 / std::max (1.0, blocksPerRelease)));
}

inline float smoothingCoeffFor (double sampleRate, int samplesPerBlock, float seconds) noexcept
{
    return 1.0f - decayCoeffFor (sampleRate, samplesPerBlock, seconds);
}

// Per-sample exponent reaching ~0.1% after `seconds`.
// Wall-clock, so any block length works.
inline float decayExponentFor (double sampleRate, float seconds) noexcept
{
    if (sampleRate <= 0.0 || seconds <= 0.0f)
        return -1.0e30f;   // exp underflows to 0: instant decay

    return static_cast<float> (std::log (0.001) / (static_cast<double> (seconds) * sampleRate));
}

// Exponential fall landing exactly on 0.
// fallFloor is literal, avoiding static init.
// SamplerNode.tsx's exponentialFall() mirrors this.
constexpr float fallCurvature = 3.0f;
constexpr float fallFloor = 0.049787068f;   // `std::exp (-fallCurvature)`

inline float exponentialFall (float x) noexcept
{
    return (std::exp (-fallCurvature * x) - fallFloor) / (1.0f - fallFloor);
}

} // namespace loom::dspcoeff
