#pragma once

#include <bit>
#include <cstdint>

namespace loom::fastdsp
{

// Relative error about 2e-7. Input clamps to the normal float range.
inline float fastExp2 (float x) noexcept
{
    x = x < -126.0f ? -126.0f : (x > 126.0f ? 126.0f : x);
    const int i = (int) (x + 128.0f) - 128;
    const float t = (x - (float) i - 0.5f) * 0.693147181f;
    const float p = 1.0f + t * (1.0f + t * (0.5f + t * (1.0f / 6.0f + t * (1.0f / 24.0f
                  + t * (1.0f / 120.0f + t * (1.0f / 720.0f))))));
    return 1.41421356f * p * std::bit_cast<float> ((std::uint32_t) (i + 127) << 23);
}

inline float fastDbToGain (float db) noexcept { return fastExp2 (db * 0.166096405f); }

} // namespace loom::fastdsp
